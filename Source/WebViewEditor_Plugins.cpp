#include "WebViewEditor.h"
#include "ChainRouting.h"
#include "PluginChain.h"
#include "Vst3Library.h"

namespace
{
// A DialogWindow that routes the native close (X) button to a
// std::function, so the editor can drop the matching entry from
// vst3EditorWindows. The default DialogWindow::closeButtonPressed()
// only hides the window, which leaves a dangling unique_ptr in the
// map and makes the next "Edit" click a no-op.
class Vst3EditorWindow : public juce::DialogWindow
{
public:
    Vst3EditorWindow (const juce::String& name,
                      juce::Colour bg,
                      bool escapeCloses,
                      bool hasTitleBar)
        : juce::DialogWindow (name, bg, escapeCloses, hasTitleBar)
    {
    }

    std::function<void()> onCloseRequested;

    // The plugin instance this window edits. Used by rekeyVst3EditorWindows
    // to reattach the window to its slot after a move, since the slot index
    // (the map key) shifts while the instance itself survives.
    juce::AudioPluginInstance* pluginPtr = nullptr;

    void closeButtonPressed() override
    {
        if (onCloseRequested)
            onCloseRequested();
        else
            juce::DialogWindow::closeButtonPressed();
    }
};

// Read a string property from a juce::var (the type every
// event-listener payload is), returning `defaultValue` if the
// property is absent. var::operator[] has a const char* overload
// and returns a void var for missing keys, so the usual
// JS-style `data.chain ?? defaultValue` translates cleanly. A
// DynamicObject* also works because var has a converting
// constructor from ReferenceCountedObject*, which DynamicObject
// inherits from.
juce::String getStringProp (const juce::var& v, const char* name, const juce::String& defaultValue)
{
    const auto& prop = v[name];
    return prop.isVoid() ? defaultValue : prop.toString();
}
}

juce::String BluePrinterWebViewEditor::defaultChainId() const
{
    const auto& all = audioProcessor.getChains();
    return all.empty() ? juce::String() : all.front()->getChainId();
}

void BluePrinterWebViewEditor::openVst3Editor (const juce::String& chain, int slotIndex)
{
    auto* target = audioProcessor.getChainById (chain);
    if (target == nullptr)
        return;
    auto& windowMap = editorWindows[chain];

    // If there's already an editor open for this slot, just bring it forward.
    if (windowMap.count (slotIndex) > 0)
    {
        if (auto* existing = windowMap[slotIndex].get())
            existing->toFront (true);
        return;
    }

    auto* plugin = target->getPlugin (slotIndex);
    if (plugin == nullptr)
        return;

    std::unique_ptr<juce::AudioProcessorEditor> editor (plugin->createEditorIfNeeded());
    if (editor == nullptr)
    {
        sendNotification ("This plugin has no editor UI.", "info");
        return;
    }

    const auto chainName = target->getName();
    const auto label = chainName.isNotEmpty() ? chainName : "chain";
    auto title = plugin->getName() + " (" + label + " " + juce::String (slotIndex + 1) + ")";
    auto window = std::make_unique<Vst3EditorWindow> (title,
                                                      juce::Colours::darkgrey,
                                                      true,  // has close button
                                                      true); // has title bar
    window->pluginPtr = plugin;
    // The native X button must clean up the right editor-window map
    // entry. Without this the window just hides, the map keeps a
    // stale unique_ptr, and the next "Edit" click is a no-op. The
    // window's *current* key is resolved at close time rather than
    // captured here: a slot move re-keys the map (rekeyVst3EditorWindows),
    // so a captured slotIndex could point at the wrong slot.
    auto* windowPtr = static_cast<juce::DialogWindow*> (window.get());
    window->onCloseRequested = [this, chain, windowPtr]()
    {
        const auto chainIt = editorWindows.find (chain);
        if (chainIt == editorWindows.end())
            return;
        auto& windowMap = chainIt->second;
        for (auto it = windowMap.begin(); it != windowMap.end(); ++it)
        {
            if (it->second.get() == windowPtr)
            {
                closeVst3Editor (chain, it->first, true);
                return;
            }
        }
    };
    window->setContentOwned (editor.release(), true);
    window->centreWithSize (window->getContentComponent()->getWidth(),
                            window->getContentComponent()->getHeight());
    window->setVisible (true);

    windowMap[slotIndex] = std::move (window);
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::closeVst3Editor (const juce::String& chain, int slotIndex, bool deleteAfterClose)
{
    juce::ignoreUnused (deleteAfterClose);
    const auto chainIt = editorWindows.find (chain);
    if (chainIt == editorWindows.end())
        return;
    auto& windowMap = chainIt->second;
    const auto it = windowMap.find (slotIndex);
    if (it == windowMap.end())
        return;
    // Clear the close callback before destroying the window so a
    // re-entrant closeButtonPressed() (e.g. from the native X being
    // clicked as we're tearing down) doesn't try to call back into us
    // mid-destruction. The map's pointer type is juce::DialogWindow;
    // the actual object is a Vst3EditorWindow.
    if (auto* w = static_cast<Vst3EditorWindow*> (it->second.get()))
        w->onCloseRequested = nullptr;
    // Dropping the unique_ptr deletes the DialogWindow, which deletes the
    // AudioProcessorEditor (set via setContentOwned).
    windowMap.erase (it);
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::closeAllVst3Editors()
{
    editorWindows.clear();
}

void BluePrinterWebViewEditor::rekeyVst3EditorWindows()
{
    // Re-key every chain's editor map so a slot that was moved stays
    // attached to its window. The plugin instance survives the move
    // (the move just shifts the slot index), so we match each window's
    // stored plugin pointer against the chain's current slots instead of
    // looking up the old key's path — by now that path belongs to a
    // different slot, so it would resolve to the wrong index.
    for (auto& chainEntry : editorWindows)
    {
        auto* chain = audioProcessor.getChainById (chainEntry.first);
        auto& windowMap = chainEntry.second;
        if (chain == nullptr)
        {
            // Chain gone: drop any lingering windows.
            windowMap.clear();
            continue;
        }
        if (windowMap.empty())
            continue;

        std::map<int, std::unique_ptr<juce::DialogWindow>> rebuilt;
        for (auto& entry : windowMap)
        {
            auto* window = static_cast<Vst3EditorWindow*> (entry.second.get());
            auto* plugin = window != nullptr ? window->pluginPtr : nullptr;
            int newIndex = -1;
            if (plugin != nullptr)
            {
                for (int i = 0; i < chain->getNumPlugins(); ++i)
                {
                    if (chain->getPlugin (i) == plugin)
                    {
                        newIndex = i;
                        break;
                    }
                }
            }
            if (newIndex >= 0)
                rebuilt[newIndex] = std::move (entry.second);
            // If the plugin is gone (slot removed / instance replaced) the
            // unique_ptr drops here, closing the window.
        }
        windowMap = std::move (rebuilt);
    }
}

void BluePrinterWebViewEditor::emitVst3ChainSnapshot()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("folder", Vst3Library::getDefaultVst3Folder().getFullPathName());

    // How many input channels the current bus layout provides — the UI
    // renders that many per-chain input checkboxes.
    obj->setProperty ("inputChannels", audioProcessor.getTotalNumInputChannels());
    obj->setProperty ("outputChannels", audioProcessor.getTotalNumOutputChannels());

    // Every chain. The shape of each chain's state is what
    // PluginChain::getChainState emits — { id, name, color, inputs,
    // wantsMidi, recordOnCapture, volume, muted, midiChannels,
    // slots: [{ path, bypassed, name }] } — so the frontend can render
    // an arbitrary number of panels. ("color" rides getChainState, so
    // it is in every snapshot and in the persisted bundle alike.)
    juce::Array<juce::var> chainsArray;
    for (auto& chain : audioProcessor.getChains())
        chainsArray.add (chain->getChainState());
    obj->setProperty ("chains", chainsArray);

    // Enabled standalone MIDI input devices (router order) for the
    // per-chain device picker. Each chain's own "midiInputDevice" rides
    // getChainState(); empty in DAW hosts (no per-device routing there).
    {
        juce::Array<juce::var> midiDevices;
        for (const auto& name : audioProcessor.getAvailableMidiInputDevices())
            midiDevices.add (name);
        obj->setProperty ("midiInputDevices", midiDevices);
    }

    // The cached scan result is owned by the shared Vst3Library so it
    // survives host save/load. Reading it here means the "Available
    // plugins" list is restored on launch without re-walking the
    // VST3 folder.
    {
        const auto available = audioProcessor.getVst3Library().getAvailablePlugins();
        if (auto* arr = available.getArray())
            obj->setProperty ("plugins", juce::var (*arr));
        else
            obj->setProperty ("plugins", juce::var (juce::Array<juce::var>()));
    }

    // Hand the blocklist to the UI so it can show the user which
    // plugins are being skipped and let them unblock entries. The
    // blocklist is folder-wide (shared between both chains).
    {
        juce::Array<juce::var> blocklist;
        for (const auto& path : audioProcessor.getVst3Library().getBlocklist())
            blocklist.add (path);
        obj->setProperty ("blocklist", blocklist);
    }

    // Tell the UI which FX slots currently have an open native
    // editor window, so it can show "Close" instead of "Edit" for
    // those rows and let the user close the window from the chain
    // panel. Each entry includes the chain id so the UI knows which
    // panel's "Close" button to wire up.
    {
        juce::Array<juce::var> openEditors;
        auto pushOpen = [&openEditors](const juce::String& chain,
                                       const std::map<int, std::unique_ptr<juce::DialogWindow>>& windowMap)
        {
            for (const auto& entry : windowMap)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty ("chain", chain);
                o->setProperty ("index", entry.first);
                openEditors.add (juce::var (o));
            }
        };
        for (const auto& chainEntry : editorWindows)
            pushOpen (chainEntry.first, chainEntry.second);
        obj->setProperty ("openEditors", openEditors);
    }

    obj->setProperty ("restoreError", audioProcessor.getLastChainRestoreError());
    obj->setProperty ("restoring", audioProcessor.isChainRestoreInProgress());
    obj->setProperty ("chainPresets", audioProcessor.getChainPresetsSnapshot());
    obj->setProperty ("quarantine", audioProcessor.getPluginQuarantineSnapshot());

    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (obj));
}

void BluePrinterWebViewEditor::refreshChainEditorBindings()
{
    // Wire each chain's slot-removal callback so a removed slot closes
    // its editor window, and drop window maps for chains that no
    // longer exist. Also un-wire stale chains' callbacks (they'd fire
    // after removeChain's clear() otherwise).
    juce::StringArray liveIds;
    for (auto& chain : audioProcessor.getChains())
    {
        const juce::String chainId = chain->getChainId();
        liveIds.add (chainId);
        chain->onSlotRemoved = [this, chainId](int index)
        {
            const auto chainIt = editorWindows.find (chainId);
            if (chainIt != editorWindows.end())
                chainIt->second.erase (index);
        };
    }
    for (auto it = editorWindows.begin(); it != editorWindows.end();)
    {
        if (! liveIds.contains (it->first))
            it = editorWindows.erase (it);
        else
            ++it;
    }
}

void BluePrinterWebViewEditor::handleAddChain (const juce::var& data)
{
    const auto name = getStringProp (data, "name", {});
    int mask = ChainInputBoth;
    if (auto* arr = data["inputs"].getArray())
    {
        mask = ChainInputNone;
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 0 && ch < 8)
                mask |= (1 << ch);
        }
    }
    const bool wantsMidi = ! data.hasProperty ("wantsMidi")
                        || static_cast<bool> (data["wantsMidi"]);
    const bool record = ! data.hasProperty ("recordOnCapture")
                     || static_cast<bool> (data["recordOnCapture"]);

    const auto id = audioProcessor.addChain (name, mask, wantsMidi, record);
    if (id.isEmpty())
    {
        sendNotification ("Failed to add chain.", "error");
        return;
    }
    refreshChainEditorBindings();
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleRemoveChain (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    if (chainId.isEmpty())
        return;
    if (audioProcessor.removeChain (chainId))
    {
        refreshChainEditorBindings();
        emitVst3ChainSnapshot();
    }
}

void BluePrinterWebViewEditor::handleMoveChain (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    if (chainId.isEmpty())
        return;

    const int delta = static_cast<int> (data["delta"]);
    // moveChain persists and notifies pluginChainChanged plus the
    // jam/live listeners, so Studio, Jam Mode and Stage Mode all
    // refresh from that one notification — no snapshot emit here.
    audioProcessor.moveChain (chainId, delta);
}

void BluePrinterWebViewEditor::handleRenameChain (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const auto name = getStringProp (data, "name", {});
    if (chainId.isEmpty() || name.isEmpty())
        return;
    if (audioProcessor.renameChain (chainId, name))
        emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleSetChainInputs (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    uint32_t mask = ChainInputNone;
    if (auto* arr = data["inputs"].getArray())
    {
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 0 && ch < ChainRouting::maxBusChannels)
                mask |= (uint32_t (1) << ch);
        }
    }
    if (chainId.isNotEmpty())
        audioProcessor.setChainInputs (chainId, mask);
}

void BluePrinterWebViewEditor::handleSetChainOutput (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const int outputOffset = static_cast<int> (data["outputOffset"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainOutput (chainId, outputOffset);
}

void BluePrinterWebViewEditor::handleSetChainRecord (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool enabled = static_cast<bool> (data["enabled"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainRecordOnCapture (chainId, enabled);
}

void BluePrinterWebViewEditor::handleSetChainVolume (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    if (chainId.isNotEmpty())
        audioProcessor.setChainVolume (chainId, static_cast<float> (data["volume"]));
}

void BluePrinterWebViewEditor::handleSetChainMute (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool muted = static_cast<bool> (data["muted"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMute (chainId, muted);
}

void BluePrinterWebViewEditor::handleSetChainMonitorSolo (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool solo = static_cast<bool> (data["solo"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMonitorSolo (chainId, solo);
}

void BluePrinterWebViewEditor::handleSetChainMonitorMute (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool muted = static_cast<bool> (data["muted"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMonitorMute (chainId, muted);
}

void BluePrinterWebViewEditor::handleSetChainColor (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    // "" is a valid value here (clear the colour), unlike the name in
    // handleRenameChain, so only the chain id is required.
    const auto color = getStringProp (data, "color", {});
    if (chainId.isNotEmpty() && audioProcessor.setChainColor (chainId, color))
        emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleSetChainMidiChannels (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    uint16_t mask = 0;
    if (auto* arr = data["channels"].getArray())
    {
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 1 && ch <= 16)
                mask = static_cast<uint16_t> (mask | (1u << (ch - 1)));
        }
    }
    if (chainId.isNotEmpty())
        audioProcessor.setChainMidiChannels (chainId, mask);
}

void BluePrinterWebViewEditor::handleSetChainMidiInputDevice (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const auto device = getStringProp (data, "device", {});
    if (chainId.isNotEmpty() && audioProcessor.setChainMidiInputDevice (chainId, device))
        emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleSaveChainPreset (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", defaultChainId());
    const auto name = getStringProp (data, "name", {});
    const bool overwrite = static_cast<bool> (data.getProperty ("overwrite", false));

    juce::String error;
    if (! audioProcessor.saveChainPreset (chainId, name, overwrite, error))
    {
        sendNotification (error == "exists"
                              ? "A preset named \"" + name.trim() + "\" already exists."
                              : (error.isNotEmpty() ? error : "Could not save the preset."),
                          "error");
        return;
    }

    sendNotification ("Saved preset \"" + name.trim() + "\".", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleLoadChainPreset (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", defaultChainId());
    const auto file = getStringProp (data, "file", {});

    juce::String error, warning;
    if (! audioProcessor.loadChainPreset (chainId, file, error, warning))
    {
        sendNotification (error.isNotEmpty() ? error : "Could not load the preset.", "error");
        return;
    }

    sendNotification (warning.isNotEmpty() ? warning : juce::String ("Loaded preset."),
                      warning.isNotEmpty() ? "info" : "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleRenameChainPreset (const juce::var& data)
{
    const auto file = getStringProp (data, "file", {});
    const auto name = getStringProp (data, "name", {});
    const bool overwrite = static_cast<bool> (data.getProperty ("overwrite", false));

    juce::String error;
    if (! audioProcessor.renameChainPreset (file, name, overwrite, error))
    {
        sendNotification (error == "exists"
                              ? "A preset named \"" + name.trim() + "\" already exists."
                              : (error.isNotEmpty() ? error : "Could not rename the preset."),
                          "error");
        return;
    }

    sendNotification ("Renamed preset to \"" + name.trim() + "\".", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleDeleteChainPreset (const juce::var& data)
{
    const auto file = getStringProp (data, "file", {});

    juce::String error;
    if (! audioProcessor.deleteChainPreset (file, error))
    {
        sendNotification (error.isNotEmpty() ? error : "Could not delete the preset.", "error");
        return;
    }

    sendNotification ("Deleted preset.", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::scanVst3Folder (const juce::File& folder)
{
    // Drop the request if a scan is already in flight so we don't race
    // on the active scan state.
    if (activeScan != nullptr)
        return;

    if (! folder.isDirectory())
    {
        sendNotification ("Folder not found: " + folder.getFullPathName(), "error");
        return;
    }

    auto state = std::make_unique<Vst3ScanState>();
    state->folder = folder;
    state->files  = Vst3Library::findVst3Files (folder);
    activeScan = std::move (state);

    // Push an empty chain snapshot so the UI can show the folder path
    // right away. The PluginChain's cached scan result is left alone
    // until the scan finishes; this just refreshes the frontend.
    {
        auto* empty = new juce::DynamicObject();
        empty->setProperty ("folder", folder.getFullPathName());
        empty->setProperty ("plugins", juce::var (juce::Array<juce::var>()));
        webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (empty));
    }

    emitScanProgress (true, 0, activeScan->files.size(), juce::String());
}

void BluePrinterWebViewEditor::scanDefaultVst3Folder()
{
    scanVst3Folder (Vst3Library::getDefaultVst3Folder());
}

void BluePrinterWebViewEditor::runScanStep()
{
    if (activeScan == nullptr)
        return;

    // The per-file describe runs on a worker thread (see
    // Vst3Library::describeVst3FileAsync) so a misbehaving .vst3 —
    // modal license dialog, hung initialize(), throwing factory call —
    // can be timed out and skipped without ever blocking the message
    // thread. While a describe is in flight we just wait for its
    // callback to advance the index.
    if (activeScan->asyncScanInFlight)
        return;

    const int idx = activeScan->currentIndex;
    const int total = activeScan->files.size();

    if (idx >= total)
    {
        // Commit the accumulated plugin list to the Vst3Library (which
        // persists it in the host state) and push the final snapshot.
        // The scan result rides in the same persisted bundle as the
        // chains, so arm the debounced save or the list would vanish
        // on the next launch.
        audioProcessor.getVst3Library().setAvailablePlugins (juce::var (activeScan->pluginArray));
        audioProcessor.persistPluginChain();
        {
            auto* result = new juce::DynamicObject();
            result->setProperty ("folder", activeScan->folder.getFullPathName());
            result->setProperty ("plugins", juce::var (activeScan->pluginArray));
            webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (result));
        }

        emitScanProgress (false, total, total, juce::String());
        activeScan.reset();
        return;
    }

    const auto& file = activeScan->files[idx];
    activeScan->asyncScanInFlight = true;

    // Same timeout as addPluginAsync: 10s is enough for any well-behaved
    // VST3 factory call, and short enough that one bad plugin doesn't
    // stall the whole folder scan.
    constexpr int kDescribeTimeoutMs = 10000;

    audioProcessor.getVst3Library().describeVst3FileAsync (
        file, kDescribeTimeoutMs,
        [this, file, weakToken = std::weak_ptr<int> (aliveToken)]
        (const Vst3Library::DescribeResult& result)
        {
            // The editor may have been destroyed (or the scan reset)
            // while the worker was running. Bail out without touching
            // any editor state in that case — the DescribeWaiter is
            // self-deleting so we don't have to clean it up here.
            if (weakToken.expired() || disposed.load (std::memory_order_acquire))
                return;
            if (activeScan == nullptr)
                return;

            if (result.timedOut)
            {
                sendNotification ("Timed out scanning " + file.getFileName()
                                  + ". You can block this plugin so it isn't tried again.",
                                  "error");
            }
            else if (result.error.isNotEmpty())
            {
                sendNotification ("Failed to scan " + file.getFileName() + ": "
                                  + result.error, "error");
            }
            else if (auto* arr = result.descriptions.getArray())
            {
                for (const auto& v : *arr)
                    activeScan->pluginArray.add (v);
            }

            const int nextIndex = activeScan->currentIndex + 1;
            emitScanProgress (true, nextIndex, activeScan->files.size(), file.getFileName());
            activeScan->asyncScanInFlight = false;
            activeScan->currentIndex = nextIndex;
        });
}

void BluePrinterWebViewEditor::emitScanProgress (bool active, int current, int total, const juce::String& currentFile)
{
    auto* p = new juce::DynamicObject();
    p->setProperty ("active", active);
    p->setProperty ("current", current);
    p->setProperty ("total", total);
    p->setProperty ("folder", activeScan != nullptr ? activeScan->folder.getFullPathName() : juce::String());
    p->setProperty ("currentFile", currentFile);
    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ScanProgressEvent), juce::var (p));
}

void BluePrinterWebViewEditor::addVst3FromPath (const juce::String& chain, const juce::File& vst3File,
                                                const juce::String& pluginId)
{
    // The path may be a loose .vst3 binary OR a .vst3 bundle directory
    // (e.g. ...\Axxess.vst3, whose real binary lives inside
    // Contents/x86_64-win/). exists() covers both; existsAsFile() would
    // reject bundle directories.
    if (! vst3File.exists())
    {
        sendNotification ("Plugin file not found: " + vst3File.getFullPathName(), "error");
        return;
    }

    auto* target = audioProcessor.getChainById (chain);
    if (target == nullptr)
    {
        sendNotification ("Chain no longer exists.", "error");
        return;
    }

    // Same-chain duplicates are rejected up front: two instances of the
    // same .vst3 in one chain crash some plugins (Neural DSP "X" amp
    // sims — heap fault in the first instance's window proc when the
    // second one is prepared). Duplicates across different chains are
    // fine and stay allowed.
    if (target->hasPluginFile (vst3File, pluginId))
    {
        sendNotification (vst3File.getFileName() + " is already in this chain.", "error");
        return;
    }

    // Async load with a 10s timeout. The worker thread runs the
    // VST3 factory call (which can pop up a modal license dialog
    // for expired-license plugins), so the message thread stays
    // responsive and we can bail out if the plugin hangs.
    // A manual add also lifts any quarantine on this plugin: the user
    // is explicitly asking for a fresh try. If it crashes again, the
    // next restore quarantines it anew (the failed add was never
    // persisted).
    audioProcessor.clearPluginQuarantineForFile (vst3File.getFileName());
    // Record the plugin about to load (message thread; the load drivers
    // run there) so even a fail-fast crash mid-load leaves a nameable
    // suspect for the next launch's quarantine.
    audioProcessor.notifyPluginLoadStarting (vst3File.getFileName());
    constexpr int kLoadTimeoutMs = 10000;
    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    target->addPluginAsync (
        vst3File, kLoadTimeoutMs,
        [safeThis, vst3File](int slotIndex,
                             const juce::String& name,
                             const juce::String& error,
                             bool timedOut)
        {
            if (safeThis == nullptr)
                return;
            if (timedOut)
            {
                // The worker thread may still be creating the instance
                // after a timeout, so the load-op stays set: a crash
                // from that abandoned worker must still be nameable.
                auto* payload = new juce::DynamicObject();
                payload->setProperty ("path",   vst3File.getFullPathName());
                payload->setProperty ("name",   vst3File.getFileName());
                payload->setProperty ("error",  error);
                payload->setProperty ("timedOut", true);
                safeThis->webView.emitEventIfBrowserIsVisible (
                    juce::Identifier (backendVst3LoadFailedEvent), juce::var (payload));
                safeThis->sendNotification ("Timed out loading " + vst3File.getFileName()
                                  + ". You can block this plugin so it isn't tried again.", "error");
                return;
            }

            if (slotIndex < 0)
            {
                // Real load failure: the worker returned, nothing is in
                // flight anymore.
                safeThis->audioProcessor.notifyPluginLoadFinished();
                auto* payload = new juce::DynamicObject();
                payload->setProperty ("path",   vst3File.getFullPathName());
                payload->setProperty ("name",   vst3File.getFileName());
                payload->setProperty ("error",  error);
                payload->setProperty ("timedOut", false);
                safeThis->webView.emitEventIfBrowserIsVisible (
                    juce::Identifier (backendVst3LoadFailedEvent), juce::var (payload));
                safeThis->sendNotification ("Failed to add plugin: " + error, "error");
                return;
            }

            safeThis->sendNotification ("Added " + vst3File.getFileName() + " (" + name + ")", "ok");
            safeThis->audioProcessor.notifyPluginLoadFinished();
            safeThis->emitVst3ChainSnapshot();
        },
        pluginId);
}

void BluePrinterWebViewEditor::pickVst3FileAndAdd (const juce::String& chain)
{
    auto start = Vst3Library::getDefaultVst3Folder();
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Add VST3 plugin",
        start,
        "*.vst3",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectFiles;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, chain](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (result == juce::File())
        {
            safeThis->sendNotification ("Add plugin cancelled.", "info");
            return;
        }

        safeThis->addVst3FromPath (chain, result);
    });
}
