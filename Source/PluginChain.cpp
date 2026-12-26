#include "PluginChain.h"

#include <algorithm>
#include <future>
#include <thread>
#include "ChainRouting.h"
#include "PluginProcessor.h"

namespace
{
void prepareSlotBuffer (ChainSlot& slot, int samplesPerBlock)
{
    if (slot.plugin == nullptr)
        return;
    const int neededChannels = juce::jmax (
        2, juce::jmax (slot.plugin->getTotalNumInputChannels(),
                       slot.plugin->getTotalNumOutputChannels()));
    const int neededSamples = juce::jmax (512, samplesPerBlock);
    slot.slotBuffer.setSize (neededChannels, neededSamples, false, true, true);
}

void runSlotAdapted (ChainSlot& slot,
                     juce::AudioBuffer<float>& chainBuf,
                     juce::MidiBuffer& midi)
{
    if (slot.plugin == nullptr)
        return;

    const int pluginIn   = juce::jmax (0, slot.plugin->getTotalNumInputChannels());
    const int pluginOut  = juce::jmax (0, slot.plugin->getTotalNumOutputChannels());
    const int chainCh    = chainBuf.getNumChannels();
    const int numSamples = chainBuf.getNumSamples();

    // Fast path: plugin I/O matches the chain buffer width exactly (the common
    // stereo-in/stereo-out case on a stereo interface) — zero copy.
    if (pluginIn == chainCh && pluginOut == chainCh)
    {
        slot.plugin->processBlock (chainBuf, midi);
        return;
    }

    const int neededCh = juce::jmax (2, juce::jmax (pluginIn, pluginOut));
    if (slot.slotBuffer.getNumChannels() >= neededCh
        && slot.slotBuffer.getNumSamples() >= numSamples)
    {
        juce::AudioBuffer<float> view (slot.slotBuffer.getArrayOfWritePointers(),
                                       neededCh, numSamples);
        ChainRouting::prepareSlotInput (view, chainBuf, pluginIn, numSamples);
        slot.plugin->processBlock (view, midi);
        ChainRouting::commitSlotOutput (chainBuf, view, pluginOut, numSamples);
        return;
    }

    // Defensive fallback if a host sent an oversized block before prepare.
    slot.plugin->processBlock (chainBuf, midi);
}
} // namespace

PluginChain::PluginChain (Vst3Library& lib)
    : library (lib)
{
    // Register the VST3 format. addFormat takes ownership and deletes it
    // in the format manager's destructor.
    formatManager.addFormat (std::make_unique<juce::VST3PluginFormat>());
#if JUCE_PLUGINHOST_AU && JUCE_MAC
    formatManager.addFormat (std::make_unique<juce::AudioUnitPluginFormat>());
#endif

    // The audio thread refills this snapshot every block; reserving it here
    // guarantees that push_back never allocates in processBlock.
    blockSlots.reserve (static_cast<size_t> (maxSlots));
}

PluginChain::~PluginChain()
{
    // By the time a chain is destroyed it has been retired for the required
    // snapshot refills (see BluePrinterAudioProcessor::retiredChains), so no
    // audio block can still be referencing these slots. Release the plugins
    // the host never released, drop our listeners first so a plugin that
    // notifies as it dies never calls back into a half-destroyed chain, then
    // let the slots (and their plugins) go.
    const auto releaseSlot = [this] (const std::shared_ptr<ChainSlot>& slot)
    {
        if (slot == nullptr || slot->plugin == nullptr)
            return;

        if (prepared)
            slot->plugin->releaseResources();

        slot->plugin->removeListener (this);
        detachParameterListeners (*slot->plugin);
    };

    for (auto& slot : slots)
        releaseSlot (slot);

    // Retired slots were detached when they were removed; they may still be
    // prepared, so release them too.
    for (auto& retired : retiredSlots)
        if (retired.slot != nullptr && retired.slot->plugin != nullptr && prepared)
            retired.slot->plugin->releaseResources();

    prepared = false;
    slots.clear();
    retiredSlots.clear();
    pendingSlots.clear();
}

void PluginChain::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    currentBlockSize  = samplesPerBlock;

    // Host thread with the audio callback stopped: safe to drop the stale
    // snapshot here, which also releases any last reference the audio thread
    // was holding to a retired slot. The forced collection then frees those
    // slots (their generation deadline is meaningless now that the snapshot
    // is gone), so a stopped device never retains them indefinitely.
    blockSlots.clear();
    collectRetiredSlots (true);

    const juce::ScopedLock sl (lock);
    for (auto& slot : slots)
    {
        if (slot->plugin != nullptr)
        {
            prepareSlotBuffer (*slot, samplesPerBlock);
            slot->plugin->prepareToPlay (sampleRate, samplesPerBlock);
        }
    }

    prepared = true;
}

void PluginChain::releaseResources()
{
    {
        const juce::ScopedLock sl (lock);
        for (auto& slot : slots)
        {
            if (slot->plugin != nullptr)
                slot->plugin->releaseResources();
        }
    }

    prepared = false;

    // Audio is stopped here too, so the snapshot can go and the retired slots
    // it may have pinned can be freed.
    blockSlots.clear();
    collectRetiredSlots (true);
}

int PluginChain::getActiveLatencySamples() const
{
    const juce::ScopedLock sl (lock);
    int total = 0;
    for (auto& slot : slots)
        if (slot->plugin != nullptr && ! slot->bypassed)
            total += juce::jmax (0, slot->plugin->getLatencySamples());
    return total;
}

int PluginChain::refreshActiveLatencySamples() const
{
    // tryEnter: the message thread may be mutating the slot list (add /
    // remove / bypass). The audio thread must never wait on it, so on
    // contention fall back to the value processBlock cached from the
    // snapshot it actually processes.
    if (! lock.tryEnter())
        return activeLatencySamples.load (std::memory_order_acquire);

    int total = 0;
    for (auto& slot : slots)
        if (slot->plugin != nullptr && ! slot->bypassed)
            total += juce::jmax (0, slot->plugin->getLatencySamples());

    lock.exit();
    activeLatencySamples.store (total, std::memory_order_release);
    return total;
}

double PluginChain::getTailLengthSeconds() const
{
    // Serial slots: each plugin's tail feeds the next one, so the chain's
    // total tail is the sum (see the header).
    const juce::ScopedLock sl (lock);
    double total = 0.0;
    for (auto& slot : slots)
        if (slot->plugin != nullptr && ! slot->bypassed)
            total += juce::jmax (0.0, slot->plugin->getTailLengthSeconds());
    return total;
}

void PluginChain::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // Refresh the shared_ptr snapshot of runnable slots. tryEnter: the
    // message thread may be mutating the list (add/remove/bypass), and
    // blocking here would stall the audio thread inside a plugin's UI
    // operation. On contention the previous block's snapshot is reused —
    // it is still valid, because its shared_ptrs keep those slots alive even
    // if they have just been removed (they then sit in retiredSlots).
    if (lock.tryEnter())
    {
        blockSlots.clear();
        for (auto& slot : slots)
            if (slot->plugin != nullptr && ! slot->bypassed)
                blockSlots.push_back (slot);
        lock.exit();

        // Publish the refill AFTER the snapshot is rebuilt: the retired list
        // only frees a slot once this generation has advanced past its
        // deadline, i.e. once at least two refills have dropped it from the
        // snapshot. Bumped here (not per block) so a reused snapshot never
        // counts as progress.
        slotSnapshotGeneration.fetch_add (1, std::memory_order_release);
    }

    // Plugin delay compensation (0046): cache the active latency of the
    // snapshot this block actually runs, so the processor's per-block refresh
    // can fall back to it when the slot lock is busy. Bypassed slots are
    // already absent from blockSlots; a chain with nothing active reports 0.
    {
        int total = 0;
        for (auto& slot : blockSlots)
            if (slot->plugin != nullptr)
                total += juce::jmax (0, slot->plugin->getLatencySamples());
        activeLatencySamples.store (total, std::memory_order_release);
    }

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    // Smooth input-mute ("Trails / Spillover", 0070): ramp chain input to 0 or 1
    // over ~6 ms before running slots so reverb/delay tails ring out cleanly.
    const float targetInputGain = inputMuted.load (std::memory_order_acquire) ? 0.0f : 1.0f;
    if (currentInputGain != targetInputGain)
    {
        const double sr = currentSampleRate.load (std::memory_order_acquire);
        const int rampLen = juce::jmax (1, static_cast<int> (sr * 0.006));
        const int steps = juce::jmin (numSamples, rampLen);
        const float endGain = (steps >= rampLen)
            ? targetInputGain
            : currentInputGain + (targetInputGain - currentInputGain) * (static_cast<float> (steps) / static_cast<float> (rampLen));
        for (int ch = 0; ch < numChannels; ++ch)
        {
            buffer.applyGainRamp (ch, 0, steps, currentInputGain, endGain);
            if (steps < numSamples && targetInputGain == 0.0f)
                buffer.clear (ch, steps, numSamples - steps);
        }
        currentInputGain = endGain;
    }
    else if (currentInputGain == 0.0f)
    {
        buffer.clear();
    }

    const bool flushNotesOff = pendingAllNotesOff.exchange (false, std::memory_order_acq_rel);

    if (! wantsMidi.load (std::memory_order_acquire))
    {
        // MIDI pass-through switched off for this chain: hand the plugins an
        // empty buffer (or All-Notes-Off + Sustain-Off on disarm so held synth
        // notes never stick).
        juce::MidiBuffer controlMidi;
        if (flushNotesOff)
        {
            for (int ch = 1; ch <= 16; ++ch)
            {
                controlMidi.addEvent (juce::MidiMessage::controllerEvent (ch, 64, 0), 0);
                controlMidi.addEvent (juce::MidiMessage::allNotesOff (ch), 0);
            }
        }
        for (auto& slot : blockSlots)
            runSlotAdapted (*slot, buffer, controlMidi);
    }
    else
    {
        if (flushNotesOff)
        {
            for (int ch = 1; ch <= 16; ++ch)
            {
                midi.addEvent (juce::MidiMessage::controllerEvent (ch, 64, 0), 0);
                midi.addEvent (juce::MidiMessage::allNotesOff (ch), 0);
            }
        }
        for (auto& slot : blockSlots)
            runSlotAdapted (*slot, buffer, midi);
    }
}

void PluginChain::refreshActivePluginCount()
{
    int count = 0;
    for (auto& slot : slots)
        if (slot->plugin != nullptr && ! slot->bypassed)
            ++count;

    activePluginCount.store (count, std::memory_order_release);
}

void PluginChain::collectRetiredSlots (bool force)
{
    if (retiredSlots.empty())
        return;

    const auto generation = slotSnapshotGeneration.load (std::memory_order_acquire);

    // Never falls back to wall-clock time: if audio is paused (or this chain
    // is skipped because it has no active plugins) the slot is retained
    // rather than risking a release while the audio thread's snapshot still
    // holds it. prepareToPlay/releaseResources force a collection after
    // clearing blockSlots with audio stopped.
    for (auto it = retiredSlots.begin(); it != retiredSlots.end();)
    {
        if (force || generation >= it->deadlineGeneration)
        {
            if (it->slot != nullptr && it->slot->plugin != nullptr && prepared)
                it->slot->plugin->releaseResources();
            it = retiredSlots.erase (it);
        }
        else
        {
            ++it;
        }
    }
}

void PluginChain::attachParameterListeners (juce::AudioProcessor& plugin)
{
    for (auto* param : plugin.getParameters())
        if (param != nullptr)
            param->addListener (this);
}

void PluginChain::detachParameterListeners (juce::AudioProcessor& plugin)
{
    for (auto* param : plugin.getParameters())
        if (param != nullptr)
            param->removeListener (this);
}

juce::AudioPluginInstance* PluginChain::createInstance (const juce::File& file,
                                                        juce::String& outName,
                                                        juce::String& outError,
                                                        juce::String& outPluginId,
                                                        const juce::String& pluginId)
{
    juce::OwnedArray<juce::PluginDescription> types;
    BluePrinterAudioProcessor::setCrashOp ("scanning VST3 descriptions (findAllTypesForFile)", file.getFileName().toRawUTF8());
    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        if (auto* format = formatManager.getFormat (i))
            format->findAllTypesForFile (types, file.getFullPathName());
    }

    if (types.isEmpty())
    {
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
        outError = "No VST3 plugin found in file: " + file.getFullPathName();
        return nullptr;
    }

    // Multi-plugin bundles (Waves WaveShell, MeldaProduction,
    // Kilohearts, …) pack many types into one .vst3: load the one the
    // caller named, falling back to the first type so existing calls
    // (empty pluginId, or an id this bundle no longer offers) behave
    // exactly as before.
    auto* desc = types.getFirst();
    if (pluginId.isNotEmpty())
    {
        for (auto* candidate : types)
        {
            if (candidate->createIdentifierString() == pluginId)
            {
                desc = candidate;
                break;
            }
        }
    }
    outPluginId = desc->createIdentifierString();
    BluePrinterAudioProcessor::setCrashOp ("instantiating plugin (createPluginInstance)", file.getFileName().toRawUTF8());
    auto instance = formatManager.createPluginInstance (*desc,
                                                        currentSampleRate.load(),
                                                        currentBlockSize.load(),
                                                        outError);
    if (instance != nullptr)
        outName = instance->getName();
    // Clear the op so a crash after this load is not misattributed to it.
    BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
    return instance.release();
}

int PluginChain::addPlugin (const juce::File& vst3File, juce::String& outError,
                            const juce::String& pluginId)
{
    // exists() (not existsAsFile()): the path may be a .vst3 bundle
    // directory rather than a loose binary file.
    if (! vst3File.exists())
    {
        outError = "File not found: " + vst3File.getFullPathName();
        return -1;
    }

    if (library.isBlocked (vst3File))
    {
        outError = "Plugin is blocked: " + vst3File.getFileName();
        return -1;
    }

    if (hasPluginFile (vst3File, pluginId))
    {
        outError = "Plugin is already in this chain: " + vst3File.getFileName();
        return -1;
    }

    // Bounded so the audio-thread snapshot's reserved capacity always covers
    // every slot.
    if (getNumPlugins() >= maxSlots)
    {
        outError = "This chain is full (" + juce::String (maxSlots) + " plugins).";
        return -1;
    }

    juce::String pluginName;
    juce::String chosenPluginId;
    auto* instance = createInstance (vst3File, pluginName, outError, chosenPluginId, pluginId);
    if (instance == nullptr)
        return -1;

    // Owned from here on so an early return can't leak the instance.
    std::unique_ptr<juce::AudioPluginInstance> ownedInstance (instance);

    // Listen for parameter/structure changes inside the plugin so the
    // owner can persist tweaks (onChanged). Attached here on the
    // message thread; removed before the plugin is destroyed.
    ownedInstance->addListener (this);
    attachParameterListeners (*ownedInstance);

    // Eager prepare only when the host already knows the real device
    // configuration (isDevicePrepared). Before that the chain's rate /
    // block size still hold the 44100/512 defaults, which are NOT the
    // config the plugin will actually run with — preparing twice (fake
    // defaults, then the host's real values) tears the DSP graph down
    // and rebuilds it at a new block size, one of the things that makes
    // Neural DSP "X" amp sims die with a heap fault. The host's own
    // prepareToPlay covers every loaded chain (and a plugin that loads
    // after the device started gets the eager prepare with real values).
    if (BluePrinterAudioProcessor::isDevicePrepared())
    {
        BluePrinterAudioProcessor::setCrashOp ("preparing plugin (prepareToPlay)", vst3File.getFileName().toRawUTF8());
        ownedInstance->prepareToPlay (currentSampleRate.load(), currentBlockSize.load());
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
    }

    auto slot = std::make_shared<ChainSlot>();
    slot->plugin = std::move (ownedInstance);
    slot->name = pluginName.isNotEmpty() ? pluginName : vst3File.getFileNameWithoutExtension();
    slot->path = vst3File.getFullPathName();
    slot->pluginId = chosenPluginId;
    prepareSlotBuffer (*slot, currentBlockSize.load());

    {
        const juce::ScopedLock sl (lock);
        slots.push_back (std::move (slot));
        refreshActivePluginCount();
    }

    if (onChanged)
        onChanged();
    return getNumPlugins() - 1;
}

bool PluginChain::hasPluginFile (const juce::File& file, const juce::String& pluginId) const
{
    const juce::ScopedLock sl (lock);
    const auto canonical = file.getFullPathName();
    for (const auto& slot : slots)
    {
        // Different sub-plugins of one multi-plugin bundle may coexist;
        // an unknown id on either side counts as the same plugin, so
        // two instances of one single-plugin .vst3 (Neural DSP "X")
        // stay rejected exactly as before.
        if (slot->path == canonical
            && (pluginId.isEmpty() || slot->pluginId.isEmpty() || slot->pluginId == pluginId))
            return true;
    }
    return false;
}

int PluginChain::finalizeAsyncLoad (std::unique_ptr<juce::AudioPluginInstance> instance,
                                    const juce::String& name,
                                    const juce::File& file,
                                    const juce::String& pluginId)
{
    // Runs on the message thread (timer callback). prepareToPlay is
    // safe to call here; the chain's prepareToPlay will be called by
    // the host later with the actual sample rate, but we want the
    // plugin ready in case the host queries state before then.
    if (hasPluginFile (file, pluginId))
        return -1;

    // Bounded so the audio-thread snapshot's reserved capacity always covers
    // every slot. Refused before attaching listeners so the instance is
    // simply released.
    if (getNumPlugins() >= maxSlots)
        return -1;

    // Listen for parameter/structure changes inside the plugin so the
    // owner can persist tweaks (onChanged). Attached here on the
    // message thread; removed before the plugin is destroyed.
    instance->addListener (this);
    attachParameterListeners (*instance);

    // Same eager-prepare gate as addPlugin: before the host's own
    // prepareToPlay the chain's currentSampleRate/currentBlockSize are
    // the 44100/512 defaults, which are not the config this plugin will
    // actually run with. Preparing twice with a block-size change
    // crashed Neural DSP "X" amp sims (heap fault / stack-cookie
    // fail-fast at load); the host's prepareToPlay (device open / DAW
    // transport start) prepares every chain once, with real values.
    if (BluePrinterAudioProcessor::isDevicePrepared())
    {
        BluePrinterAudioProcessor::setCrashOp ("preparing plugin (finalizeAsyncLoad)", file.getFileName().toRawUTF8());
        instance->prepareToPlay (currentSampleRate.load(), currentBlockSize.load());
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
    }

    auto slot = std::make_shared<ChainSlot>();
    slot->plugin = std::move (instance);
    slot->name = name.isNotEmpty() ? name : file.getFileNameWithoutExtension();
    slot->path = file.getFullPathName();
    slot->pluginId = pluginId;
    prepareSlotBuffer (*slot, currentBlockSize.load());

    int newIndex = 0;
    {
        const juce::ScopedLock sl (lock);
        slots.push_back (std::move (slot));
        refreshActivePluginCount();
        newIndex = static_cast<int> (slots.size()) - 1;
    }

    if (onChanged)
        onChanged();
    return newIndex;
}

bool PluginChain::addPluginAsync (const juce::File& vst3File,
                                  int timeoutMs,
                                  LoadCallback callback,
                                  const juce::String& pluginId)
{
    // exists() (not existsAsFile()): the path may be a .vst3 bundle
    // directory rather than a loose binary file.
    if (! vst3File.exists())
    {
        if (callback) callback (-1, {}, "File not found: " + vst3File.getFullPathName(), false);
        return false;
    }

    if (library.isBlocked (vst3File))
    {
        if (callback) callback (-1, {}, "Plugin is blocked: " + vst3File.getFileName(), false);
        return false;
    }

    if (hasPluginFile (vst3File, pluginId))
    {
        if (callback) callback (-1, {}, "Plugin is already in this chain: " + vst3File.getFileName(), false);
        return false;
    }

    // Result struct returned by the worker via the future. Uses
    // std::string for the metadata so the struct is properly movable
    // (juce::String has no move assignment). The waiter converts to
    // juce::String on the message thread. The future is std::future
    // (not shared_future) so get() returns by value rather than by
    // const reference, which is required to move the unique_ptr out.
    struct LoadResult
    {
        std::unique_ptr<juce::AudioPluginInstance> instance;
        std::string name;
        std::string error;
        std::string pluginId;
    };

    // Shared state between the worker thread and the polling timer.
    // The promise is captured by the worker; the future is held by
    // the waiter via the `pending` shared_ptr.
    struct PendingLoad
    {
        juce::File file;
        std::future<LoadResult> future;
    };

    auto pending = std::make_shared<PendingLoad>();
    pending->file = vst3File;

    auto promise = std::make_shared<std::promise<LoadResult>>();
    pending->future = promise->get_future();

    // The apartment task below holds a raw `this` (createInstance reads the
    // chain's format manager and prepared rate/block size) and so does the
    // polling waiter. The owner must therefore keep this chain alive until
    // the load finishes: see hasLoadsInFlight / the processor's retirement
    // collector. A timed-out load keeps the count set, because its abandoned
    // worker can still touch the chain — the chain is leaked instead of being
    // freed under it.
    loadsInFlight.fetch_add (1, std::memory_order_acq_rel);

    // Run the synchronous createInstance on the plugin UI apartment
    // (see getPluginUiApartment in PluginProcessor.h), not a bare
    // detached worker. Third-party factories create windows during
    // instantiation (Neural DSP "X" amp sims show UI even at load);
    // windows created from a pump-less worker belong to a thread
    // nobody pumps, and their queued messages ended up dispatched
    // reentrantly by the app's main loop — a second X instance died
    // with a -1-pointer deref inside its own window code while still
    // inside its factory. On the apartment, plugin windows only ever
    // pump there; the main loop never sees them.
    getPluginUiApartment().post ([this, vst3File, promise, pluginId]() mutable
    {
        LoadResult r;
        juce::String name, error, chosenPluginId;
        r.instance.reset (createInstance (vst3File, name, error, chosenPluginId, pluginId));
        r.name     = name.toStdString();
        r.error    = error.toStdString();
        r.pluginId = chosenPluginId.toStdString();
        try
        {
            promise->set_value (std::move (r));
        }
        catch (...)
        {
            // The waiter gave up (timeout) and destroyed the future;
            // abandon the instance instead of terminating on the
            // broken promise (std::future_error).
        }
    });

    // Polling timer on the message thread. Fires every 50 ms to check
    // whether the worker finished, and bails out with timedOut=true if
    // the deadline is reached first.
    struct LoadWaiter : private juce::Timer
    {
        PluginChain* chain = nullptr;
        std::shared_ptr<PendingLoad> pending;
        LoadCallback callback;
        int64_t deadlineMs = 0;

        void startWaiting (int timeoutMs)
        {
            deadlineMs = juce::Time::currentTimeMillis() + timeoutMs;
            startTimer (50);
        }

        void timerCallback() override
        {
            if (pending->future.wait_for (std::chrono::milliseconds (0)) == std::future_status::ready)
            {
                stopTimer();

                // Pull the result out of the future on the message
                // thread. std::future::get() returns by value, so
                // move semantics work for the unique_ptr member.
                LoadResult result;
                try
                {
                    result = pending->future.get();
                }
                catch (...)
                {
                    result = {};
                }

                const juce::String name     = juce::String (std::move (result.name));
                const juce::String error    = juce::String (std::move (result.error));
                const juce::String pluginId = juce::String (std::move (result.pluginId));

                int slotIndex = -1;
                if (result.instance != nullptr)
                    slotIndex = chain->finalizeAsyncLoad (std::move (result.instance),
                                                          name,
                                                          pending->file,
                                                          pluginId);

                if (callback)
                    callback (slotIndex, name,
                              slotIndex < 0 ? error : juce::String(),
                              false);

                // The worker finished and the waiter is done: the chain may
                // be reclaimed from here on.
                chain->loadsInFlight.fetch_sub (1, std::memory_order_acq_rel);
                delete this;
                return;
            }

            if (juce::Time::currentTimeMillis() >= deadlineMs)
            {
                stopTimer();
                // Worker still running. We abandon it: the future will
                // eventually resolve and the resulting instance will be
                // destroyed when the future is destroyed. The worker
                // thread itself is not killed (unsafe in C++). The load
                // count intentionally stays set: the abandoned worker can
                // still call into this chain, so the chain must outlive it
                // (see hasLoadsInFlight).
                if (callback)
                    callback (-1, {},
                              "Timed out loading plugin: " + pending->file.getFullPathName(),
                              true);
                delete this;
            }
        }
    };

    auto* waiter = new LoadWaiter();
    waiter->chain = this;
    waiter->pending = pending;
    waiter->callback = std::move (callback);
    waiter->startWaiting (timeoutMs);
    return true;
}

bool PluginChain::removePlugin (int index)
{
    const int removedIndex = index;
    std::shared_ptr<ChainSlot> removed;
    {
        const juce::ScopedLock sl (lock);
        if (index < 0 || index >= static_cast<int> (slots.size()))
            return false;

        removed = std::move (slots[static_cast<size_t> (index)]);
        slots.erase (slots.begin() + index);
        refreshActivePluginCount();
    }

    // Stop listening to the plugin now (message thread; JUCE's listener
    // lists are lock-protected), but do NOT release or destroy it: the audio
    // thread may still be inside processBlock with this slot in its
    // snapshot. It is destroyed once the snapshot has dropped it.
    if (removed != nullptr && removed->plugin != nullptr)
    {
        removed->plugin->removeListener (this);
        detachParameterListeners (*removed->plugin);
    }

    if (removed != nullptr)
        retiredSlots.push_back (RetiredSlot {
            std::move (removed),
            slotSnapshotGeneration.load (std::memory_order_acquire) + retireGraceRefills });

    if (onSlotRemoved)
        onSlotRemoved (removedIndex);
    if (onChanged)
        onChanged();
    return true;
}

bool PluginChain::setBypass (int index, bool shouldBypass)
{
    {
        const juce::ScopedLock sl (lock);
        if (index < 0 || index >= static_cast<int> (slots.size()))
            return false;
        slots[index]->bypassed = shouldBypass;
        refreshActivePluginCount();
    }
    if (onChanged)
        onChanged();
    return true;
}

bool PluginChain::movePlugin (int fromIndex, int toIndex)
{
    {
        const juce::ScopedLock sl (lock);
        const int n = static_cast<int> (slots.size());
        if (fromIndex < 0 || fromIndex >= n) return false;
        if (toIndex   < 0 || toIndex   >= n) return false;
        if (fromIndex == toIndex) return true;

        auto slot = std::move (slots[static_cast<size_t> (fromIndex)]);
        slots.erase (slots.begin() + fromIndex);
        slots.insert (slots.begin() + toIndex, std::move (slot));
    }
    if (onChanged)
        onChanged();
    return true;
}

void PluginChain::clear()
{
    std::vector<std::shared_ptr<ChainSlot>> removed;
    std::vector<int> removedIndices;
    {
        const juce::ScopedLock sl (lock);
        removed.reserve (slots.size());
        removedIndices.reserve (slots.size());
        for (size_t i = 0; i < slots.size(); ++i)
        {
            removed.push_back (std::move (slots[i]));
            removedIndices.push_back (static_cast<int> (i));
        }
        slots.clear();
        pendingSlots.clear();
        refreshActivePluginCount();
    }

    // Same rule as removePlugin: detach our listeners now, but keep the slot
    // (and its plugin) alive until the audio thread's snapshot can no longer
    // reference it.
    const auto deadlineGeneration = slotSnapshotGeneration.load (std::memory_order_acquire)
                                  + retireGraceRefills;

    for (auto& slot : removed)
    {
        if (slot != nullptr && slot->plugin != nullptr)
        {
            slot->plugin->removeListener (this);
            detachParameterListeners (*slot->plugin);
        }

        if (slot != nullptr)
            retiredSlots.push_back (RetiredSlot { std::move (slot), deadlineGeneration });
    }

    if (onSlotRemoved)
    {
        for (int idx : removedIndices)
            onSlotRemoved (idx);
    }
    if (onChanged)
        onChanged();
}

int PluginChain::getNumPlugins() const
{
    const juce::ScopedLock sl (lock);
    return static_cast<int> (slots.size());
}

juce::AudioPluginInstance* PluginChain::getPlugin (int index) const
{
    const juce::ScopedLock sl (lock);
    if (index < 0 || index >= static_cast<int> (slots.size()))
        return nullptr;
    return slots[static_cast<size_t> (index)]->plugin.get();
}

juce::String PluginChain::getSlotName (int index) const
{
    const juce::ScopedLock sl (lock);
    if (index < 0 || index >= static_cast<int> (slots.size()))
        return {};
    return slots[static_cast<size_t> (index)]->name;
}

juce::String PluginChain::getSlotPath (int index) const
{
    const juce::ScopedLock sl (lock);
    if (index < 0 || index >= static_cast<int> (slots.size()))
        return {};
    return slots[static_cast<size_t> (index)]->path;
}

bool PluginChain::isSlotBypassed (int index) const
{
    const juce::ScopedLock sl (lock);
    if (index < 0 || index >= static_cast<int> (slots.size()))
        return false;
    return slots[static_cast<size_t> (index)]->bypassed;
}

juce::var PluginChain::getChainState() const
{
    auto* obj = new juce::DynamicObject();

    // Per-chain identity and routing config. Inputs are serialized as
    // an array of channel indices so a future multi-channel bus slots
    // in without a format break; MIDI channels are 1-based.
    obj->setProperty ("id", chainId);
    obj->setProperty ("name", name);
    obj->setProperty ("color", color);
    juce::Array<juce::var> inputArray;
    const uint32_t mask = inputMask.load (std::memory_order_acquire);
    for (int ch = 0; ch < ChainRouting::maxBusChannels; ++ch)
        if ((mask & (uint32_t (1) << ch)) != 0)
            inputArray.add (ch);
    obj->setProperty ("inputs", inputArray);
    obj->setProperty ("outputChannelOffset", outputChannelOffset.load (std::memory_order_acquire));
    obj->setProperty ("recordOnCapture", recordOnCapture.load (std::memory_order_acquire));
    obj->setProperty ("volume", volumeDb.load (std::memory_order_acquire));
    obj->setProperty ("muted", muted.load (std::memory_order_acquire));
    obj->setProperty ("monitorSolo", monitorSolo.load (std::memory_order_acquire));
    obj->setProperty ("monitorMuted", monitorMuted.load (std::memory_order_acquire));

    juce::Array<juce::var> midiChannels;
    const uint16_t midiMask = midiChannelsMask.load (std::memory_order_acquire);
    for (int ch = 1; ch <= 16; ++ch)
        if ((midiMask & (1u << (ch - 1))) != 0)
            midiChannels.add (ch);
    obj->setProperty ("midiChannels", midiChannels);
    obj->setProperty ("midiInputDevice", midiInputDevice);

    const juce::ScopedLock sl (lock);
    juce::Array<juce::var> slotArray;
    for (const auto& slot : slots)
    {
        auto* slotObj = new juce::DynamicObject();
        slotObj->setProperty ("path",     slot->path);
        slotObj->setProperty ("bypassed", slot->bypassed);
        slotObj->setProperty ("name",     slot->name);
        if (slot->pluginId.isNotEmpty())
            slotObj->setProperty ("pluginId", slot->pluginId);

        if (slot->plugin != nullptr)
        {
            juce::MemoryBlock stateData;
            slot->plugin->getStateInformation (stateData);
            slotObj->setProperty ("state", stateData.toBase64Encoding());
        }

        slotArray.add (juce::var (slotObj));
    }
    obj->setProperty ("slots", slotArray);
    obj->setProperty ("pending", static_cast<int> (pendingSlots.size()));
    obj->setProperty ("wantsMidi", wantsMidi.load (std::memory_order_acquire));
    return juce::var (obj);
}

void PluginChain::setChainState (const juce::var& state, juce::String& outError)
{
    clear();

    auto* obj = state.getDynamicObject();
    if (obj == nullptr)
        return;

    // Identity + routing config. Missing fields (pre-multi-chain
    // states) keep the defaults set by the processor.
    if (obj->hasProperty ("id"))
        chainId = obj->getProperty ("id").toString();
    if (obj->hasProperty ("name"))
        name = obj->getProperty ("name").toString();
    // Absent in states saved before chain colours existed: default "".
    if (obj->hasProperty ("color"))
        setColor (obj->getProperty ("color").toString());
    else
        color.clear();
    if (obj->hasProperty ("inputs"))
    {
        if (auto* inputArray = obj->getProperty ("inputs").getArray())
        {
            uint32_t mask = ChainInputNone;
            for (const auto& v : *inputArray)
            {
                const int ch = static_cast<int> (v);
                if (ch >= 0 && ch < ChainRouting::maxBusChannels)
                    mask |= (uint32_t (1) << ch);
            }
            inputMask.store (mask, std::memory_order_release);
        }
        else if (obj->getProperty ("inputs").isInt() || obj->getProperty ("inputs").isDouble())
        {
            // Old integer-mask shape, kept for robustness.
            inputMask.store (static_cast<uint32_t> (static_cast<int> (obj->getProperty ("inputs"))),
                             std::memory_order_release);
        }
    }
    if (obj->hasProperty ("outputChannelOffset"))
        setOutputChannelOffset (static_cast<int> (obj->getProperty ("outputChannelOffset")));
    if (obj->hasProperty ("recordOnCapture"))
        recordOnCapture.store (static_cast<bool> (obj->getProperty ("recordOnCapture")),
                               std::memory_order_release);
    applyRigSettings (*obj);

    // Monitor-only flags belong to a saved project state but not to a preset.
    if (obj->hasProperty ("monitorSolo"))
        monitorSolo.store (static_cast<bool> (obj->getProperty ("monitorSolo")),
                           std::memory_order_release);
    if (obj->hasProperty ("monitorMuted"))
        monitorMuted.store (static_cast<bool> (obj->getProperty ("monitorMuted")),
                            std::memory_order_release);

    // Standalone per-device MIDI routing. Absent in states saved before
    // the field existed: "" (All MIDI Devices). The index is processor-
    // resolved once the enabled-device list is known.
    if (obj->hasProperty ("midiInputDevice"))
        setMidiInputDevice (obj->getProperty ("midiInputDevice").toString());
    else
        setMidiInputDevice ({});

    juce::StringArray failedPaths;
    queueSlotsFromState (obj->getProperty ("slots"), failedPaths);

    if (! failedPaths.isEmpty())
    {
        // Surface a single-line summary via outError. Callers that want
        // per-plugin details can call Vst3Library::getBlocklist() and
        // ask the user whether to add the failures to it.
        outError = "Skipped " + juce::String (failedPaths.size())
                 + " plugin(s) (use the blocklist to skip them in future): "
                 + failedPaths.joinIntoString (", ");
    }

    // Stash for getLastRestoreError() so the UI can show it on open.
    {
        const juce::ScopedLock sl (restoreErrorLock);
        lastRestoreError = outError;
    }
}

void PluginChain::applyPresetState (const juce::var& presetPayload, juce::String& outError)
{
    clear();

    auto* obj = presetPayload.getDynamicObject();
    if (obj == nullptr)
        return;

    // Rig mix/MIDI settings only. Deliberately NOT id/name/inputs/
    // recordOnCapture/monitorSolo/monitorMuted — a preset is the rig, not
    // the project wiring.
    applyRigSettings (*obj);

    juce::StringArray failedPaths;
    queueSlotsFromState (obj->getProperty ("slots"), failedPaths);

    if (! failedPaths.isEmpty())
        outError = "Skipped " + juce::String (failedPaths.size())
                 + " plugin(s): " + failedPaths.joinIntoString (", ");

    if (onChanged)
        onChanged();
}

void PluginChain::applyRigSettings (const juce::DynamicObject& obj)
{
    if (obj.hasProperty ("volume"))
        volumeDb.store (static_cast<float> (obj.getProperty ("volume")),
                        std::memory_order_release);
    if (obj.hasProperty ("muted"))
        muted.store (static_cast<bool> (obj.getProperty ("muted")),
                     std::memory_order_release);
    // Missing in states saved before the toggle existed — leave the default
    // (true) to preserve old behaviour.
    if (obj.hasProperty ("wantsMidi"))
        wantsMidi.store (static_cast<bool> (obj.getProperty ("wantsMidi")),
                         std::memory_order_release);

    // Copy the property to a local before calling getArray(): getProperty
    // returns a temporary and the array pointer must outlive the condition.
    const auto midiChannelsVar = obj.getProperty ("midiChannels");
    if (auto* midiArray = midiChannelsVar.getArray())
    {
        uint16_t midiMask = 0;
        for (const auto& v : *midiArray)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 1 && ch <= 16)
                midiMask = static_cast<uint16_t> (midiMask | (1u << (ch - 1)));
        }
        midiChannelsMask.store (midiMask, std::memory_order_release);
    }
}

void PluginChain::queueSlotsFromState (const juce::var& slotArray,
                                       juce::StringArray& failedPaths)
{
    if (! slotArray.isArray())
        return;

    for (int i = 0; i < slotArray.size(); ++i)
    {
        auto* slotObj = slotArray[i].getDynamicObject();
        if (slotObj == nullptr)
            continue;

        const juce::String path = slotObj->getProperty ("path").toString();
        if (path.isEmpty())
            continue;

        const juce::String pluginId = slotObj->getProperty ("pluginId").toString();

        const juce::File file (path);
        if (library.isBlocked (file))
        {
            // The blocklist already covers this; don't re-attempt to load.
            failedPaths.add (path);
            continue;
        }

        // Same-chain duplicate (see hasPluginFile). Two instances of the
        // same .vst3 in one chain crash some plugins (Neural DSP "X"
        // amp sims), so the second one is skipped here too — restoring
        // an older saved state with a duplicate slot must never take the
        // whole app down at startup.
        if (hasPluginFile (file, pluginId))
        {
            failedPaths.add (path);
            continue;
        }

        // DEFERRED LOAD. The slot is queued, not instantiated: the
        // processor's restore driver (timerCallback) loads pending
        // slots one per message-loop turn. Synchronously instantiating
        // several plugins in a row keeps the message thread inside
        // plugin code for hundreds of ms; a window message the plugins
        // queue during their own setup then gets dispatched reentrantly
        // and crashes some plugins (Neural DSP "X" amp sims — heap fault
        // in the first instance's window proc). One slot per loop turn
        // gives every plugin's pending messages an idle moment to fire.
        // The bypass flag and the saved state blob travel with the slot
        // and are applied by the driver after the instance is ready.
        PendingSlot pending;
        pending.file = file;
        pending.name = slotObj->getProperty ("name").toString();
        pending.bypassed = static_cast<bool> (slotObj->getProperty ("bypassed"));
        pending.stateBase64 = slotObj->getProperty ("state").toString();
        pending.pluginId = pluginId;
        pendingSlots.push_back (std::move (pending));
    }
}

bool PluginChain::hasPendingSlots() const
{
    const juce::ScopedLock sl (lock);
    return ! pendingSlots.empty();
}

PluginChain::PendingSlot PluginChain::popPendingSlot()
{
    const juce::ScopedLock sl (lock);
    PendingSlot slot;
    if (! pendingSlots.empty())
    {
        slot = std::move (pendingSlots.front());
        pendingSlots.erase (pendingSlots.begin());
    }
    return slot;
}

juce::String PluginChain::getLastRestoreError() const
{
    const juce::ScopedLock sl (restoreErrorLock);
    return lastRestoreError;
}

void PluginChain::clearLastRestoreError()
{
    const juce::ScopedLock sl (restoreErrorLock);
    lastRestoreError.clear();
}
