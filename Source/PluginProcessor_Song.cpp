#include "PluginProcessor.h"
#include "CaptureCopy.h"

#include <algorithm>
#include <limits>

//==============================================================================
// Song Builder, Song Capture, Song Playback, Song Export & Song Audio Store
// (0065 / 0068)

void BluePrinterAudioProcessor::publishSongPlaybackSnapshot (std::shared_ptr<SongPlaybackSnapshot> next)
{
    std::shared_ptr<const SongPlaybackSnapshot> previous;
    uint64_t previousPublishedGeneration = 0;
    {
        const juce::ScopedLock sl (songPlaybackLock);
        previous = std::move (songPlaybackSnapshot);
        previousPublishedGeneration = songPlaybackPublishedGeneration;
        songPlaybackSnapshot = std::move (next);
        // Record the refill count this snapshot starts from (still under the
        // lock, so a concurrent audio refill cannot slip between the two).
        songPlaybackPublishedGeneration = songSnapshotGeneration.load (std::memory_order_acquire);
    }

    if (previous == nullptr)
        return;

    // The audio thread refills under the same lock and bumps the generation
    // inside it. If it has not done so since that snapshot became current, it
    // never copied it into blockSongPlayback, so the message thread can drop
    // it right here. This keeps repeated Play/Stop on a paused device bounded
    // (at most the current mix is retained).
    if (songSnapshotGeneration.load (std::memory_order_acquire) == previousPublishedGeneration)
        return;

    RetiredSongPlayback retired;
    retired.snapshot = std::move (previous);
    retired.deadlineGeneration = songSnapshotGeneration.load (std::memory_order_acquire)
                               + retireGraceRefills;
    retiredSongPlaybacks.push_back (std::move (retired));
}

void BluePrinterAudioProcessor::collectRetiredSongPlaybacks (bool force)
{
    // Same generation discipline as retired chains: the first successful
    // refill after retirement drops the snapshot from blockSongPlayback, the
    // second confirms, and only then is the message-thread reference released
    // (freeing the up-to-256 MB mix here, never in processBlock). `force` is
    // only used where prepareToPlay/releaseResources cleared the snapshot with
    // audio stopped.
    if (retiredSongPlaybacks.empty())
        return;

    const auto generation = songSnapshotGeneration.load (std::memory_order_acquire);
    retiredSongPlaybacks.erase (std::remove_if (retiredSongPlaybacks.begin(), retiredSongPlaybacks.end(),
        [generation, force] (const RetiredSongPlayback& retired)
        {
            return force || generation >= retired.deadlineGeneration;
        }),
        retiredSongPlaybacks.end());
}

bool BluePrinterAudioProcessor::exportSongTakeDryToFile (const juce::String& songId,
                                                         const juce::String& sectionId,
                                                         const juce::String& takeId,
                                                         const juce::File& file,
                                                         juce::String& outError)
{
    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        outError = "Song not found.";
        return false;
    }
    const SongTake* foundTake = nullptr;
    for (const auto& sec : song->sections)
    {
        if (sec.id != sectionId)
            continue;
        for (const auto& t : sec.takes)
        {
            if (t.id == takeId)
            {
                foundTake = &t;
                break;
            }
        }
    }
    if (foundTake == nullptr || foundTake->dryFile.isEmpty())
    {
        outError = "No dry (DI) file was saved for this take.";
        return false;
    }
    const auto src = songAudio.resolveTakeFile (songId, foundTake->dryFile);
    if (src == juce::File() || ! src.existsAsFile())
    {
        outError = "The dry (DI) file is missing from disk.";
        return false;
    }
    if (file.hasFileExtension (".wav") || file.getFileExtension().isEmpty())
    {
        if (! src.copyFileTo (file))
        {
            outError = "Could not copy dry WAV to " + file.getFullPathName();
            return false;
        }
        return true;
    }

    // Re-encode to AIFF/FLAC if user chose a different lossless format.
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (src));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
    {
        outError = "Could not decode dry file.";
        return false;
    }
    auto buf = std::make_shared<juce::AudioBuffer<float>> (
        static_cast<int> (reader->numChannels),
        static_cast<int> (reader->lengthInSamples));
    if (! reader->read (buf.get(), 0, buf->getNumSamples(), 0, true, true))
    {
        outError = "Could not read dry audio.";
        return false;
    }
    Snippet s;
    s.audio = buf;
    s.numChannels = buf->getNumChannels();
    s.numSamples = buf->getNumSamples();
    s.sampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : foundTake->sampleRate;
    return SnippetLibrary::exportSnippetToFile (s, file, false, outError);
}

juce::String BluePrinterAudioProcessor::consumeSongNotice()
{
    // Message thread only (finaliseSongCapture and the editor timer both run
    // there), so no lock is needed.
    auto notice = pendingSongNotice;
    pendingSongNotice.clear();
    return notice;
}

std::vector<Song> BluePrinterAudioProcessor::getSongs() const
{
    return songs.all();
}

void BluePrinterAudioProcessor::armSongPersist()
{
    songPersistPending = true;
    songPersistDeadline = juce::Time::currentTimeMillis() + 500;
}

void BluePrinterAudioProcessor::flushSongPersist()
{
    if (! songPersistPending)
        return;

    songPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("songs", songs.toJson());
        props->saveIfNeeded();
    }
}

bool BluePrinterAudioProcessor::saveSong (const Song& song)
{
    // Document saves are the frontend's only write path for text, chords and
    // section order. Takes and activeTakeId stay backend-owned so a save built
    // from a document that predates a capture/import/delete cannot undo it.
    const auto* stored = songs.findSanitised (song.id);
    if (! songs.upsert (SongStore::mergeFrontendDocument (song, stored)))
        return false;

    clearLastSaveError();
    armSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

void BluePrinterAudioProcessor::saveSongNow()
{
    songPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("songs", songs.toJson());
        props->saveIfNeeded();
    }
    clearLastSaveError();
    // Echo the document so the frontend can settle its explicit Save state on
    // a real backend ack instead of guessing.
    listeners.call ([](Listener& l) { l.libraryChanged(); });
}
bool BluePrinterAudioProcessor::deleteSong (const juce::String& id)
{
    if (! songs.remove (id))
        return false;

    clearLastSaveError();
    if (songPlaybackSongId == id)
        stopSongPlayback();
    if (songCaptureSongId == id)
        clearSongCaptureContext();
    songAudio.deleteSongFolder (id);

    armSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

//==============================================================================
// Song v2 (0068): song-owned takes, in-tab fixed-length capture, whole-song
// monitor playback and mixdown export. All message-thread except the
// SongCapture audio-thread write and the playback render.
void BluePrinterAudioProcessor::clearSongCaptureContext()
{
    songCapture.cancel();
    songCaptureSongId.clear();
    songCaptureSectionId.clear();
    songCaptureBars = 0;
    songCaptureTarget = 0;
}

void BluePrinterAudioProcessor::startSongCapture (const juce::String& songId,
                                                  const juce::String& sectionId)
{
    // getWritePos() > 0 also covers the few milliseconds between the
    // audio-thread auto-stop and the timer that finalises the take.
    if (songCapture.isActive() || songCapture.getWritePos() > 0
        || takeRecorder.isActive() || looper.isActive())
        return;

    clearLastSaveError();

    if (recordBuffer == nullptr || maxRecordSamples <= 0)
    {
        lastSaveError = "The audio device is not ready yet. Open an audio device and press Record again.";
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    const auto* song = songs.find (songId);
    if (song == nullptr || song->sections.empty())
    {
        pendingSongNotice = "The song could not be found — reopen it and try again.";
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    const SongSection* section = nullptr;
    for (const auto& entry : song->sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr || section->bars <= 0)
    {
        pendingSongNotice = "The section could not be found — it may have been deleted.";
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // One capture at a time: stop every other monitor source.
    stopPlayback();
    takeRecorder.stopReview();
    stopMelodyPlayback();
    if (looper.isPlaying())
        setLooperPlaying (false);
    if (looper.isActive())
        setLooperRecording (false);
    stopSongPlayback();
    clearPracticeRunning();
    takeRecorder.stopReview();

    // The song owns the tempo/meter of its take.
    bpm.store (song->bpm, std::memory_order_release);
    timeSignatureNumerator.store (song->numerator, std::memory_order_release);
    timeSignatureDenominator.store (song->denominator, std::memory_order_release);

    const auto target = LooperGrid::computeFixedLengthSamples (
        section->bars, currentSampleRate, song->bpm, currentTimeSignature());
    if (target <= 0 || target > static_cast<int64_t> (maxRecordSamples))
    {
        lastSaveError = "This section is longer than 2:00 at this tempo. Shorten it or raise the tempo.";
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    songCaptureSongId = songId;
    songCaptureSectionId = sectionId;
    songCaptureBars = section->bars;
    songCaptureTarget = target;
    metronomePosition.store (0, std::memory_order_release);
    transportPosition.store (0, std::memory_order_release);
    armDryCapture();

    const int beats = countInBeats.load (std::memory_order_acquire);
    if (metronomeEnabled.load (std::memory_order_acquire) && beats > 0)
        songCapture.armCountIn (target, beats);
    else
        songCapture.armNow (target, effectiveLatencySamples.load (std::memory_order_acquire));

    updateClockRunState();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::stopSongCapture()
{
    if (! songCapture.isActive() && songCapture.getWritePos() <= 0)
        return;

    if (songCapture.isPreRollActive())
    {
        cancelSongCapture();
        return;
    }

    songCapture.stop();
    finaliseSongCapture (false);
}

void BluePrinterAudioProcessor::cancelSongCapture()
{
    if (! songCapture.isActive() && songCapture.getWritePos() <= 0)
        return;
    disarmDryCapture();
    clearSongCaptureContext();
    transportPosition.store (0, std::memory_order_release);
    metronomePosition.store (0, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

int BluePrinterAudioProcessor::getSongCaptureBar() const
{
    if (songCaptureTarget <= 0 || currentSampleRate <= 0.0)
        return 0;
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, bpm.load (std::memory_order_acquire), currentTimeSignature());
    if (bar <= 0)
        return 0;
    return static_cast<int> (songCapture.getWritePos() / bar);
}

int BluePrinterAudioProcessor::getSongCaptureCountInBeat() const
{
    if (! songCapture.isPreRollActive())
        return 0;

    const auto beat = LooperGrid::samplesPerBeat (
        currentSampleRate,
        bpm.load (std::memory_order_acquire),
        timeSignatureDenominator.load (std::memory_order_acquire));
    if (beat <= 0.0)
        return 1;
    return 1 + static_cast<int> (metronomePosition.load (std::memory_order_acquire) / beat);
}
void BluePrinterAudioProcessor::finaliseSongCapture (bool autoStopped)
{
    const auto songId = songCaptureSongId;
    const auto sectionId = songCaptureSectionId;
    const auto target = songCaptureTarget;
    const auto captured = autoStopped
        ? target
        : juce::jmin (target, songCapture.getWritePos());

    songCapture.stop();

    if (songId.isEmpty() || sectionId.isEmpty() || captured <= 0 || recordBuffer == nullptr)
    {
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // A tap shorter than half a bar is almost always a mistake; discard it
    // with an explanation instead of silently losing the take.
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, bpm.load (std::memory_order_acquire), currentTimeSignature());
    if (bar > 0 && captured < bar / 2)
    {
        pendingSongNotice = "Section capture was too short to keep (under half a bar). "
                            "Record at least half a bar, or let it run to the end.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    std::shared_ptr<juce::AudioBuffer<float>> takeAudio;
    std::shared_ptr<juce::AudioBuffer<float>> dryAudio;
    {
        const juce::ScopedLock sl (recordLock);
        takeAudio = CaptureCopy::copyRegion (*recordBuffer, 0, static_cast<int> (captured));
    }
    dryAudio = extractCapturedDry (captured);

    if (takeAudio == nullptr)
    {
        pendingSongNotice = "The section capture could not be read — nothing was saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    const auto* existing = songs.find (songId);
    if (existing == nullptr)
    {
        pendingSongNotice = "The song was removed while recording — the take was not saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
    {
        pendingSongNotice = "The section was removed while recording — the take was not saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    juce::String takeId;
    for (int n = 1; n < 10000; ++n)
    {
        const auto candidate = "t" + juce::String (n);
        const bool taken = std::any_of (section->takes.begin(), section->takes.end(),
                                        [&candidate] (const SongTake& t) { return t.id == candidate; });
        if (! taken)
        {
            takeId = candidate;
            break;
        }
    }
    if (takeId.isEmpty())
    {
        pendingSongNotice = "This section has no free take slot — delete a take first.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    juce::String relativeFile, error;
    if (! songAudio.writeTake (songId, sectionId, takeId, *takeAudio,
                               currentSampleRate, relativeFile, error))
    {
        lastSaveError = error;
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    SongTake take;
    take.id = takeId;
    take.file = relativeFile;
    if (dryAudio != nullptr && dryAudio->getNumSamples() > 0)
    {
        juce::String dryRel, dryErr;
        if (songAudio.writeDryTake (songId, sectionId, takeId, *dryAudio,
                                    currentSampleRate, dryRel, dryErr))
            take.dryFile = dryRel;
    }
    take.lengthSamples = takeAudio->getNumSamples();
    take.sampleRate = currentSampleRate;
    take.bars = section->bars;
    take.recordedBpm = updated.bpm;
    take.createdAt = juce::Time::getCurrentTime();

    if (static_cast<int> (section->takes.size()) >= SongStore::maxTakesPerSection)
    {
        // Bounded: the oldest take goes (its file is kept on disk so a
        // user who deletes a newer one can still find it in the folder; the
        // document only references the kept takes).
        const SongTake dropped = section->takes.front();
        section->takes.erase (section->takes.begin());
        songAudio.trashTake (songId, dropped);
    }
    section->takes.push_back (take);
    section->activeTakeId = take.id;

    if (! songs.upsert (updated))
    {
        songAudio.deleteTake (songId, take);
        lastSaveError = "Could not add the take to the song.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    flushSongPersist();
    clearSongCaptureContext();
    listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
}
bool BluePrinterAudioProcessor::setSongTakeActive (const juce::String& songId,
                                                   const juce::String& sectionId,
                                                   const juce::String& takeId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    const bool exists = std::any_of (section->takes.begin(), section->takes.end(),
                                     [&takeId] (const SongTake& t) { return t.id == takeId; });
    if (! exists)
        return false;

    section->activeTakeId = takeId;
    if (! songs.upsert (updated))
        return false;

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSongTake (const juce::String& songId,
                                                const juce::String& sectionId,
                                                const juce::String& takeId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    auto it = std::find_if (section->takes.begin(), section->takes.end(),
                            [&takeId] (const SongTake& t) { return t.id == takeId; });
    if (it == section->takes.end())
        return false;

    const SongTake removed = *it;
    section->takes.erase (it);
    if (section->activeTakeId == takeId)
        section->activeTakeId = section->takes.empty() ? juce::String() : section->takes.back().id;

    if (! songs.upsert (updated))
        return false;

    songAudio.deleteTake (songId, removed);
    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::importSongTake (const juce::String& songId,
                                                const juce::String& sectionId,
                                                int snippetId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    auto snippet = library.findById (snippetId);
    if (snippet == nullptr || snippet->audio == nullptr || snippet->audio->getNumSamples() <= 0)
    {
        lastSaveError = "The library recording could not be read.";
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return false;
    }

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    juce::String takeId;
    for (int n = 1; n < 10000; ++n)
    {
        const auto candidate = "t" + juce::String (n);
        const bool taken = std::any_of (section->takes.begin(), section->takes.end(),
                                        [&candidate] (const SongTake& t) { return t.id == candidate; });
        if (! taken)
        {
            takeId = candidate;
            break;
        }
    }

    juce::String relativeFile, error;
    if (takeId.isEmpty()
        || ! songAudio.writeTake (songId, sectionId, takeId, *snippet->audio,
                                  snippet->sampleRate > 0.0 ? snippet->sampleRate : currentSampleRate,
                                  relativeFile, error))
    {
        if (error.isNotEmpty())
            lastSaveError = error;
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return false;
    }

    if (section->snippetId == snippet->id)
    {
        section->snippetId = 0;
        section->recordedBpm = 0.0f;
        section->recordedBars = 0;
    }

    SongTake take;
    take.id = takeId;
    take.file = relativeFile;
    take.lengthSamples = snippet->audio->getNumSamples();
    take.sampleRate = snippet->sampleRate > 0.0 ? snippet->sampleRate : currentSampleRate;
    take.bars = section->bars;
    take.recordedBpm = 0.0f;
    take.sourceSnippetId = snippet->id;
    take.createdAt = juce::Time::getCurrentTime();

    if (static_cast<int> (section->takes.size()) >= SongStore::maxTakesPerSection)
    {
        const SongTake dropped = section->takes.front();
        section->takes.erase (section->takes.begin());
        songAudio.trashTake (songId, dropped);
    }
    section->takes.push_back (take);
    section->activeTakeId = take.id;

    if (! songs.upsert (updated))
    {
        songAudio.deleteTake (songId, take);
        return false;
    }

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSongSection (const juce::String& songId,
                                                   const juce::String& sectionId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    auto it = std::find_if (updated.sections.begin(), updated.sections.end(),
                            [&sectionId] (const SongSection& s) { return s.id == sectionId; });
    if (it == updated.sections.end())
        return false;

    for (const auto& take : it->takes)
        songAudio.trashTake (songId, take);

    updated.sections.erase (it);
    if (! songs.upsert (updated))
        return false;

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}
bool BluePrinterAudioProcessor::buildSongMix (const Song& song, int fromSectionIndex,
                                              std::shared_ptr<const juce::AudioBuffer<float>>& outMix,
                                              int64_t& outStart, juce::String& outError)
{
    outMix.reset();
    outStart = 0;
    outError.clear();

    if (currentSampleRate <= 0.0 || song.sections.empty())
    {
        outError = "The song has no sections.";
        return false;
    }

    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, song.bpm,
        { song.numerator, song.denominator });
    if (bar <= 0)
    {
        outError = "The song tempo is not valid.";
        return false;
    }

    int totalBars = 0;
    for (const auto& section : song.sections)
        totalBars += juce::jmax (1, section.bars);

    const auto totalSamples = static_cast<int64_t> (totalBars) * bar;
    const int channels = juce::jmax (1, getTotalNumOutputChannels());
    const auto bytes = totalSamples * channels * static_cast<int64_t> (sizeof (float));
    constexpr int64_t maxPlaybackBytes = 256LL * 1024LL * 1024LL;
    if (bytes > maxPlaybackBytes || totalSamples <= 0
        || totalSamples > static_cast<int64_t> ((std::numeric_limits<int>::max)()))
    {
        outError = "This song is too long for one-pass playback. Audition sections or export from a shorter arrangement.";
        return false;
    }

    auto mix = std::make_shared<juce::AudioBuffer<float>> (channels, static_cast<int> (totalSamples));
    mix->clear();

    int64_t sectionStart = 0;
    for (int index = 0; index < static_cast<int> (song.sections.size()); ++index)
    {
        const auto& section = song.sections[static_cast<size_t> (index)];
        const auto sectionLength = static_cast<int64_t> (juce::jmax (1, section.bars)) * bar;

        const SongTake* take = nullptr;
        for (const auto& candidate : section.takes)
            if (candidate.id == section.activeTakeId)
                take = &candidate;

        if (take != nullptr)
        {
            std::shared_ptr<juce::AudioBuffer<float>> audio;
            double rate = 0.0;
            std::vector<float> peaks;
            juce::String error;
            if (songAudio.loadTake (song.id, *take, currentSampleRate, audio, rate, peaks, error)
                && audio != nullptr)
            {
                const int toCopy = static_cast<int> (juce::jmin (
                    static_cast<int64_t> (audio->getNumSamples()), sectionLength,
                    totalSamples - sectionStart));
                const int copyChannels = juce::jmin (channels, audio->getNumChannels());
                for (int ch = 0; ch < copyChannels; ++ch)
                    mix->copyFrom (ch, static_cast<int> (sectionStart), *audio, ch, 0, toCopy);
            }
        }

        sectionStart += sectionLength;
    }

    const int startIndex = juce::jlimit (0, static_cast<int> (song.sections.size()) - 1,
                                         fromSectionIndex < 0 ? 0 : fromSectionIndex);
    int64_t start = 0;
    for (int i = 0; i < startIndex; ++i)
        start += static_cast<int64_t> (juce::jmax (1, song.sections[static_cast<size_t> (i)].bars)) * bar;

    outStart = start;
    outMix = mix;
    return true;
}

bool BluePrinterAudioProcessor::setSongPlaying (bool enabled, const juce::String& songId,
                                                int fromSectionIndex, bool loopSection,
                                                juce::String* outError)
{
    if (songCapture.isActive())
    {
        if (outError != nullptr)
            *outError = "Stop the section capture first.";
        return false;
    }
    if (! enabled)
    {
        stopSongPlayback();
        return true;
    }

    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        if (outError != nullptr)
            *outError = "The song was not found.";
        return false;
    }

    std::shared_ptr<const juce::AudioBuffer<float>> mix;
    int64_t start = 0;
    juce::String error;
    if (! buildSongMix (*song, fromSectionIndex, mix, start, error))
    {
        if (outError != nullptr)
            *outError = error;
        return false;
    }

    stopSongPlayback();
    stopPlayback();
    takeRecorder.stopReview();
    stopMelodyPlayback();
    if (looper.isPlaying())
        setLooperPlaying (false);
    clearPracticeRunning();

    const int index = juce::jlimit (0, static_cast<int> (song->sections.size()) - 1,
                                    fromSectionIndex < 0 ? 0 : fromSectionIndex);
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, song->bpm,
        { song->numerator, song->denominator });
    const auto loopEnd = start + static_cast<int64_t> (juce::jmax (1, song->sections[static_cast<size_t> (index)].bars)) * bar;

    // Publish the mix, loop bounds and start as one immutable run. The audio
    // thread only adopts it once songRunGeneration names it and seeds its
    // position from startSample, so an old run can never pair with the new
    // bounds/position.
    const auto generation = songNextRunGeneration++;
    auto snapshot = std::make_shared<SongPlaybackSnapshot>();
    snapshot->audio = std::move (mix);
    snapshot->startSample = start;
    snapshot->loopStart = start;
    snapshot->loopEnd = loopEnd;
    snapshot->loopSection = loopSection;
    snapshot->generation = generation;
    publishSongPlaybackSnapshot (std::move (snapshot));

    songRunGeneration.store (generation, std::memory_order_release);
    songLoopSection.store (loopSection, std::memory_order_release);
    songPlayPos.store (start, std::memory_order_release);
    songSectionIndex.store (index, std::memory_order_release);
    songPlaybackSongId = songId;
    metronomePosition.store (start, std::memory_order_release);
    transportPosition.store (start, std::memory_order_release);

    songPlaying.store (true, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
    return true;
}

void BluePrinterAudioProcessor::stopSongPlayback()
{
    const bool wasPlaying = songPlaying.exchange (false, std::memory_order_acq_rel);
    songPlayPos.store (0, std::memory_order_release);
    songSectionIndex.store (-1, std::memory_order_release);
    if (wasPlaying)
        listeners.call ([](Listener& l) { l.transportChanged(); });
}

bool BluePrinterAudioProcessor::exportSongMixdown (const juce::String& songId,
                                                   const juce::File& target,
                                                   juce::String& outError)
{
    outError.clear();
    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        outError = "The song was not found.";
        return false;
    }

    std::shared_ptr<const juce::AudioBuffer<float>> mix;
    int64_t start = 0;
    if (! buildSongMix (*song, -1, mix, start, outError) || mix == nullptr)
        return false;

    if (! target.getParentDirectory().createDirectory())
    {
        outError = "Could not create the export folder.";
        return false;
    }

    std::unique_ptr<juce::FileOutputStream> stream (target.createOutputStream());
    if (stream == nullptr)
    {
        outError = "Could not open the export file.";
        return false;
    }

    juce::WavAudioFormat wav;
    auto* rawStream = stream.get();
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
        rawStream, currentSampleRate,
        static_cast<unsigned int> (mix->getNumChannels()), 24, {}, 0));
    if (writer == nullptr)
    {
        outError = "Could not create a WAV writer.";
        return false;
    }

    // createWriterFor takes ownership only on success; the stream
    // unique_ptr closes it on the failure path above.
    stream.release();

    if (! writer->writeFromAudioSampleBuffer (*mix, 0, mix->getNumSamples()))
    {
        outError = "Could not write the mixdown.";
        return false;
    }

    return true;
}
void BluePrinterAudioProcessor::pruneSongsAgainstLibrary()
{
    std::vector<int> validIds;
    for (const auto& snippet : library.snapshot())
        validIds.push_back (snippet->id);

    if (songs.prune (validIds))
        armSongPersist();
}
