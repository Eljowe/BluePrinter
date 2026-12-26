#include "PluginProcessor.h"
#include "SnippetMath.h"

#include <algorithm>
#include <thread>

//==============================================================================
// Snippet Library, Setlists, Tag Names, Import/Export & Library Folder

void BluePrinterAudioProcessor::startPlayback (int snippetId, int startSample, bool dry)
{
    if (songCapture.isActive())
        return;
    stopSongPlayback();
    if (snippetId < 0)
        return;

    if (takeRecorder.isRecordingRequested())
        stopRecording();

    // Snippet playback supersedes take-review playback.
    if (takeRecorder.isReviewPlaying())
        takeRecorder.stopReview();

    stopMelodyPlayback();

    // Resolve on the message thread; the audio thread must never call
    // findById (it can block on the library lock).
    auto snippet = library.findById (snippetId);
    if (snippet == nullptr || snippet->audio == nullptr)
        return;

    bool useDry = false;
    std::shared_ptr<Snippet> playbackSource = snippet;
    if (dry && snippet->hasDry())
    {
        double dryRate = snippet->sampleRate;
        juce::String dryErr;
        if (auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, dryErr))
        {
            auto drySnippet = std::make_shared<Snippet> (*snippet);
            drySnippet->audio = dryBuf;
            drySnippet->numChannels = dryBuf->getNumChannels();
            drySnippet->numSamples = dryBuf->getNumSamples();
            drySnippet->sampleRate = dryRate;
            playbackSource = std::move (drySnippet);
            useDry = true;
        }
    }

    // Snippet playback takes over the transport: the song rehearsal stops
    // (0066).
    clearPracticeRunning();

    const auto clampedStart = static_cast<int64_t> (juce::jmax (0, startSample));
    playbackGainDb.store (useDry ? 0.0f : snippet->gainDb, std::memory_order_release);

    {
        const juce::ScopedLock sl (playbackLock);
        if (playbackSnippet != nullptr)
        {
            RetiredPlaybackSnippet retired;
            retired.snippet = std::move (playbackSnippet);
            retired.deadlineGeneration = audioBlockGeneration.load (std::memory_order_acquire)
                                       + retireGraceRefills;
            retiredPlaybackSnippets.push_back (std::move (retired));
        }
        playbackSnippet = std::move (playbackSource);
    }

    playbackReadPos.store (clampedStart, std::memory_order_release);
    playbackSeekSamples.store (clampedStart, std::memory_order_release);
    playingSnippetId.store (snippetId, std::memory_order_release);
    playingSnippetDry.store (useDry, std::memory_order_release);
    playbackActive.store (true, std::memory_order_release);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setPlaybackPosition (int sample)
{
    // Message thread only. Ignore when nothing is sounding; the audio thread
    // clamps against the real snippet length when it applies the seek.
    if (! playbackActive.load (std::memory_order_acquire))
        return;

    playbackSeekSamples.store (static_cast<int64_t> (juce::jmax (0, sample)),
                               std::memory_order_release);
}

void BluePrinterAudioProcessor::stopPlayback()
{
    if (! playbackActive.load (std::memory_order_acquire)
        && playingSnippetId.load (std::memory_order_acquire) < 0)
        return;

    playbackActive.store (false, std::memory_order_release);
    playingSnippetDry.store (false, std::memory_order_release);
    playingSnippetId.store (-1, std::memory_order_release);
    playbackReadPos.store (0, std::memory_order_release);
    playbackSeekSamples.store (-1, std::memory_order_release);
    {
        const juce::ScopedLock sl (playbackLock);
        if (playbackSnippet != nullptr)
        {
            RetiredPlaybackSnippet retired;
            retired.snippet = std::move (playbackSnippet);
            retired.deadlineGeneration = audioBlockGeneration.load (std::memory_order_acquire)
                                       + retireGraceRefills;
            retiredPlaybackSnippets.push_back (std::move (retired));
        }
        playbackSnippet.reset();
    }

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

bool BluePrinterAudioProcessor::deleteSnippet (int id)
{
    // Hold a strong ref to the snippet so its data is still valid when we
    // remove the files from disk after the library forgets about it.
    auto snippet = library.findById (id);

    const bool removed = library.removeSnippet (id);
    if (removed)
    {
        if (playingSnippetId.load() == id)
            stopPlayback();

        if (snippet != nullptr)
            SnippetLibrary::deleteSavedFiles (*snippet);

        // A deleted snippet leaves every setlist (0035) and every song's
        // section link (0065).
        pruneSetlistsAgainstLibrary();
        pruneSongsAgainstLibrary();

        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
    }
    return removed;
}

bool BluePrinterAudioProcessor::updateSnippetMeta (int id, const juce::String& name, const juce::String& comments)
{
    const bool ok = library.updateMeta (id, name, comments);
    if (ok)
    {
        // Persist the change to the sidecar JSON so the edit survives a
        // reload of the library folder.
        const bool persisted = library.persistMetadata (id);
        if (! persisted)
        {
            juce::ScopedLock lock (libraryFolderLock);
            lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
        }
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return persisted;
    }
    return false;
}

bool BluePrinterAudioProcessor::setSnippetColor (int id, const juce::String& color)
{
    const bool ok = library.updateColor (id, color);
    if (ok)
    {
        // Persist the change to the sidecar JSON so the tag survives a
        // reload of the library folder.
        const bool persisted = library.persistMetadata (id);
        if (! persisted)
        {
            juce::ScopedLock lock (libraryFolderLock);
            lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
        }
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return persisted;
    }
    return false;
}

bool BluePrinterAudioProcessor::setSnippetFavourite (int id, bool favourite)
{
    if (! library.updateFavourite (id, favourite))
        return false;

    // Persist immediately: a star toggle is a discrete action, unlike the
    // gain drag, so no debounce is needed.
    const bool persisted = library.persistMetadata (id);
    if (! persisted)
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return persisted;
}

int BluePrinterAudioProcessor::setSnippetsColor (const std::vector<int>& ids, const juce::String& color)
{
    int changed = 0;
    for (int id : ids)
        if (library.updateColor (id, color))
            ++changed;

    if (changed == 0)
        return 0;

    bool persistFailed = false;
    for (int id : ids)
        if (! library.persistMetadata (id))
            persistFailed = true;
    if (persistFailed)
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }

    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return changed;
}

int BluePrinterAudioProcessor::deleteSnippets (const std::vector<int>& ids)
{
    int removed = 0;
    for (int id : ids)
    {
        auto snippet = library.findById (id);
        if (! library.removeSnippet (id))
            continue;

        if (playingSnippetId.load() == id)
            stopPlayback();
        if (snippet != nullptr)
            SnippetLibrary::deleteSavedFiles (*snippet);
        ++removed;
    }

    if (removed == 0)
        return 0;

    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();
    listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
    return removed;
}

int BluePrinterAudioProcessor::addSnippetsToSetlist (const juce::String& setlistId, const std::vector<int>& ids)
{
    if (setlists.find (setlistId) == nullptr)
        return 0;

    for (int id : ids)
        if (library.findById (id) != nullptr)
            setlists.addSnippet (setlistId, id);

    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return static_cast<int> (ids.size());
}

bool BluePrinterAudioProcessor::setSnippetGain (int id, float gainDb)
{
    if (! library.updateGain (id, gainDb))
        return false;

    // The audio thread renders the trim from an atomic, never from the
    // library's Snippet (which the message thread may be mutating). The
    // library clamps to -24..+24; mirror that here.
    if (playingSnippetId.load (std::memory_order_acquire) == id)
        playbackGainDb.store (juce::jlimit (-24.0f, 24.0f, gainDb),
                             std::memory_order_release);

    // Defer the sidecar write and the library snapshot: the Gain knob
    // emits on every pointer move, and rebuilding the whole snippets
    // payload per tick is what makes such knobs laggy. The in-memory
    // value is correct immediately.
    snippetGainPersistPending = true;
    snippetGainPersistId = id;
    snippetGainPersistDeadline = juce::Time::currentTimeMillis() + 500;
    return true;
}

void BluePrinterAudioProcessor::flushSnippetGainPersist()
{
    if (! snippetGainPersistPending)
        return;

    snippetGainPersistPending = false;
    if (! library.persistMetadata (snippetGainPersistId))
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }
    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

bool BluePrinterAudioProcessor::normalizeSnippet (int id)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr || snippet->audio == nullptr)
        return false;

    const auto& audio = *snippet->audio;
    float peak = 0.0f;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        peak = juce::jmax (peak, audio.getMagnitude (ch, 0, audio.getNumSamples()));

    if (peak <= 0.0f)
        return false;

    // Bring the peak to -1 dBFS: gainDb = targetDb - peakDb.
    const float gainDb = SnippetMath::normalizeGainDb (peak);
    if (! setSnippetGain (id, gainDb))
        return false;

    // Normalize is a one-shot user action: persist + refresh now rather
    // than waiting for the debounce.
    flushSnippetGainPersist();
    return true;
}

bool BluePrinterAudioProcessor::exportSnippetToFile (int id, const juce::File& file, bool applyGain,
                                                     juce::String& outError)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr)
    {
        outError = "Snippet no longer exists.";
        return false;
    }

    return library.exportSnippetToFile (*snippet, file, applyGain, outError);
}

bool BluePrinterAudioProcessor::exportSnippetDryToFile (int id, const juce::File& file, juce::String& outError)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr)
    {
        outError = "Snippet no longer exists.";
        return false;
    }

    double dryRate = snippet->sampleRate;
    auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, outError);
    if (dryBuf == nullptr)
        return false;

    if (file.hasFileExtension (".wav") || file.getFileExtension().isEmpty())
        return SnippetLibrary::write24BitWav (*dryBuf, dryRate, file, outError);

    Snippet drySnippet;
    drySnippet.name = snippet->name + " (DI)";
    drySnippet.audio = dryBuf;
    drySnippet.numChannels = dryBuf->getNumChannels();
    drySnippet.numSamples = dryBuf->getNumSamples();
    drySnippet.sampleRate = dryRate;
    drySnippet.gainDb = 0.0f;
    return SnippetLibrary::exportSnippetToFile (drySnippet, file, false, outError);
}

juce::StringArray BluePrinterAudioProcessor::getSupportedExportExtensions() const
{
    return SnippetLibrary::supportedExportExtensions();
}

int BluePrinterAudioProcessor::importAudioFile (const juce::File& file, juce::String& outError)
{
    const int id = library.importAudioFile (file, outError);
    if (id >= 0)
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    return id;
}

int BluePrinterAudioProcessor::importAudioFromBase64 (const juce::String& name,
                                                      const juce::String& base64,
                                                      juce::String& outError)
{
    juce::MemoryOutputStream decoded;
    if (! juce::Base64::convertFromBase64 (decoded, base64) || decoded.getDataSize() == 0)
    {
        outError = "Dropped file could not be read: " + name;
        return -1;
    }

    // The WebView cannot expose a dropped file's path, so name + byte
    // size is the stable identity for duplicate detection.
    const auto sourceKey = "drop:" + name + ":" + juce::String (decoded.getDataSize());

    auto stream = std::make_unique<juce::MemoryInputStream> (decoded.getMemoryBlock());
    const int id = library.importAudioFromStream (std::move (stream), name, sourceKey, outError);
    if (id >= 0)
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    return id;
}

void BluePrinterAudioProcessor::detectSnippetKeyAndNotes (int id)
{
    // Hold a strong ref to the snippet's audio so the worker thread
    // can run KeyDetector on it without racing against a later
    // deleteSnippet. The actual snippet mutation happens back on the
    // message thread inside the callAsync below.
    std::shared_ptr<const juce::AudioBuffer<float>> audio;
    double sampleRate = 0.0;
    {
        auto snippet = library.findById (id);
        if (snippet == nullptr || snippet->audio == nullptr)
            return;
        audio = snippet->audio;
        sampleRate = snippet->sampleRate;
        if (snippet->hasDry())
        {
            double dryRate = sampleRate;
            juce::String dryErr;
            if (auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, dryErr))
            {
                audio = std::move (dryBuf);
                sampleRate = dryRate;
            }
        }
    }

    // Clear the existing key/notes immediately so the UI flips into the
    // "detecting" state without waiting for the worker. If the worker
    // later reports nothing useful, the snippet stays empty.
    if (auto snippet = library.findById (id))
    {
        snippet->key.clear();
        snippet->keyConfidence = 0.0f;
        snippet->detectedNotes.clear();
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    }

    // The detection walks the entire audio buffer and does a 4096-point
    // FFT per frame, so it can take a few hundred ms on a long
    // snippet. Run it on a worker thread and post the result back.
    const auto alive = aliveToken;
    std::thread ([this, id, audio, sampleRate, alive]()
    {
        const KeyDetectionResult result = KeyDetector::detectKey (*audio, sampleRate);
        juce::MessageManager::callAsync ([this, id, result, alive]()
        {
            if (! alive->load (std::memory_order_acquire))
                return;
            auto snippet = library.findById (id);
            if (snippet == nullptr)
                return; // snippet was deleted while we were analysing
            snippet->key            = result.key;
            snippet->keyConfidence  = result.confidence;
            snippet->detectedNotes  = result.detectedNotes;
            if (! library.persistMetadata (id))
            {
                juce::ScopedLock lock (libraryFolderLock);
                lastSaveError = "Key detection result could not be saved to disk. Make sure a library folder is set and the file is writable.";
            }
            listeners.call ([](Listener& l) { l.libraryChanged(); });
        });
    }).detach();
}

juce::String BluePrinterAudioProcessor::getLibraryFolder() const
{
    juce::ScopedLock lock (libraryFolderLock);
    return libraryFolder.getFullPathName();
}

void BluePrinterAudioProcessor::setLibraryFolder (const juce::File& folder)
{
    {
        juce::ScopedLock lock (libraryFolderLock);
        libraryFolder = folder;
    }

    // Persist the new folder so the standalone remembers it on next
    // launch. Done before loadFromFolder so a crash mid-load still
    // leaves the folder choice saved. Must be called outside the lock
    // because persistLibraryFolder re-acquires it (CriticalSection is
    // non-reentrant).
    persistLibraryFolder();

    // Pull any pre-existing recordings from the folder so the user can
    // listen to, edit, or delete them. Skips files that are already loaded.
    if (folder.isDirectory())
    {
        juce::String loadError;
        library.loadFromFolder (folder, loadError);
    }

    // Snippets whose files vanished leave every setlist (0035) and every
    // song's section link (0065).
    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::refreshLibraryFromFolder()
{
    juce::File folder;
    {
        juce::ScopedLock lock (libraryFolderLock);
        folder = libraryFolder;
    }

    if (folder.isDirectory())
    {
        juce::String loadError;
        library.loadFromFolder (folder, loadError);
    }

    // Snippets whose files vanished leave every setlist (0035) and every
    // song's section link (0065).
    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::collectRetiredPlaybackSnippets()
{
    if (retiredPlaybackSnippets.empty())
        return;

    const auto generation = audioBlockGeneration.load (std::memory_order_acquire);
    retiredPlaybackSnippets.erase (
        std::remove_if (retiredPlaybackSnippets.begin(), retiredPlaybackSnippets.end(),
            [generation] (const RetiredPlaybackSnippet& retired)
            {
                return generation >= retired.deadlineGeneration;
            }),
        retiredPlaybackSnippets.end());
}

std::map<juce::String, juce::String> BluePrinterAudioProcessor::getTagNames() const
{
    return tagNames;
}

void BluePrinterAudioProcessor::setTagName (const juce::String& colorKey, const juce::String& name)
{
    // Message thread only — this map feeds the UI snapshot directly.
    const auto trimmed = name.trim();
    if (trimmed.isEmpty())
        tagNames.erase (colorKey);
    else
        tagNames[colorKey] = trimmed;

    // Debounce the disk write to the 30 Hz timerCallback (see
    // flushTagNamePersist): a synchronous write of the whole properties
    // file inside the WebView2 event dispatch blocks the browser's
    // message pump and can trip reentrancy crashes. The in-memory state
    // is already correct, so the UI snapshot stays fresh.
    tagPersistPending = true;
    tagPersistDeadline = juce::Time::currentTimeMillis() + 500;

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::flushTagNamePersist()
{
    if (! tagPersistPending)
        return;

    tagPersistPending = false;
    if (auto* props = getUserState())
    {
        // Serialize as a flat JSON object {"red": "name", ...} without
        // any var/DynamicObject wrapping — plain string building, so
        // nothing reference-counted can dangle. `JSON::escapeString`
        // only escapes the characters; the double quotes around each
        // key/value are ours, because JSONParser requires quoted
        // property names (an unquoted key makes the whole blob fail to
        // parse and silently drops every tag name on the next launch).
        juce::String json = "{";
        bool first = true;
        for (const auto& entry : tagNames)
        {
            if (! first)
                json += ",";
            first = false;
            json += "\"";
            json += juce::JSON::escapeString (entry.first);
            json += "\":\"";
            json += juce::JSON::escapeString (entry.second);
            json += "\"";
        }
        json += "}";

        props->setValue ("tagNames", json);
        props->saveIfNeeded();
    }
}

std::vector<SetlistEntry> BluePrinterAudioProcessor::getSetlists() const
{
    return setlists.all();
}

void BluePrinterAudioProcessor::armSetlistPersist()
{
    setlistPersistPending = true;
    setlistPersistDeadline = juce::Time::currentTimeMillis() + 500;
}

void BluePrinterAudioProcessor::flushSetlistPersist()
{
    if (! setlistPersistPending)
        return;

    setlistPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("setlists", setlists.toJson());
        props->saveIfNeeded();
    }
}

juce::String BluePrinterAudioProcessor::createSetlist (const juce::String& name, const std::vector<int>& ids)
{
    const auto id = setlists.create (name);
    if (id.isNotEmpty())
    {
        // 0065: the Song tab creates a setlist with its linked recordings in
        // section order. Skip invalid ids and duplicates; the plain
        // { name } payload leaves the setlist empty.
        for (int snippetId : ids)
            if (snippetId > 0 && library.findById (snippetId) != nullptr)
                setlists.addSnippet (id, snippetId);

        armSetlistPersist();
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    }
    return id;
}

bool BluePrinterAudioProcessor::renameSetlist (const juce::String& id, const juce::String& name)
{
    if (! setlists.rename (id, name))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSetlist (const juce::String& id)
{
    if (! setlists.remove (id))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::addSnippetToSetlist (const juce::String& id, int snippetId)
{
    if (! setlists.addSnippet (id, snippetId))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::removeSnippetFromSetlist (const juce::String& id, int snippetId)
{
    if (! setlists.removeSnippet (id, snippetId))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::setSetlistOrder (const juce::String& id, const std::vector<int>& snippetIds)
{
    if (! setlists.setOrder (id, snippetIds))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

void BluePrinterAudioProcessor::pruneSetlistsAgainstLibrary()
{
    std::vector<int> validIds;
    for (const auto& snippet : library.snapshot())
        validIds.push_back (snippet->id);

    if (setlists.prune (validIds))
        armSetlistPersist();
}

void BluePrinterAudioProcessor::persistLibraryFolder()
{
    if (auto* props = getUserState())
    {
        juce::ScopedLock lock (libraryFolderLock);
        props->setValue ("libraryFolder", libraryFolder.getFullPathName());
        props->saveIfNeeded();
    }
}
