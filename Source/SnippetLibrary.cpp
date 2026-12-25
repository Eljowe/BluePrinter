#include "SnippetLibrary.h"

namespace
{
juce::String sanitizeForFilename (const juce::String& input)
{
    auto cleaned = input.trim();
    if (cleaned.isEmpty())
        return "snippet";

    static const juce::String invalid = R"(<>:"/\|?*)";
    juce::String result;
    result.preallocateBytes (cleaned.length() * 2);

    for (int i = 0; i < cleaned.length(); ++i)
    {
        auto c = cleaned[i];
        if (c < 32 || invalid.containsChar (c))
            result << '_';
        else
            result << c;
    }

    while (result.contains ("  "))
        result = result.replace ("  ", " ");

    if (result.length() > 80)
        result = result.substring (0, 80);

    if (result.isEmpty())
        return "snippet";

    return result;
}
}

SnippetLibrary::SnippetLibrary() = default;

std::shared_ptr<Snippet> SnippetLibrary::addSnippet (std::shared_ptr<juce::AudioBuffer<float>> audio,
                                                     double sampleRate,
                                                     const juce::String& name)
{
    if (audio == nullptr || audio->getNumSamples() <= 0)
        return nullptr;

    auto snippet = std::make_shared<Snippet>();
    snippet->audio = std::move (audio);
    snippet->sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    snippet->numChannels = snippet->audio->getNumChannels();
    snippet->numSamples = snippet->audio->getNumSamples();
    snippet->name = name;
    snippet->creationTime = juce::Time::getCurrentTime();
    snippet->peaks = computePeaks (*snippet->audio, peaksPerSnippet);

    {
        const std::lock_guard<std::mutex> lock (mutex);
        snippet->id = nextId++;
        snippets.push_back (snippet);
    }

    return snippet;
}

bool SnippetLibrary::removeSnippet (int id)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto it = snippets.begin(); it != snippets.end(); ++it)
    {
        if ((*it)->id == id)
        {
            snippets.erase (it);
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::updateMeta (int id, const juce::String& name, const juce::String& comments)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->name = name.substring (0, maxNameLength);
            s->comments = comments.substring (0, maxCommentsLength);
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::updateColor (int id, const juce::String& color)
{
    // Only the 8 palette keys the UI offers, or empty to clear.
    static const juce::StringArray allowedColors {
        "", "red", "orange", "yellow", "green", "teal", "blue", "purple", "pink"
    };
    const juce::String cleaned = color.trim();
    if (! allowedColors.contains (cleaned))
        return false;

    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->color = cleaned;
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::updateGain (int id, float gainDb)
{
    const float clamped = juce::jlimit (-24.0f, 24.0f, gainDb);

    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->gainDb = clamped;
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::updateFavourite (int id, bool favourite)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->favourite = favourite;
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::updateMelody (int id, std::vector<Snippet::MelodyNote> melody)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->melody = std::move (melody);
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::markSaved (int id, const juce::String& path)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->savedPath = path;
            // Saved into the library folder: the snippet is library-owned now
            // and its external source (if any) is no longer protected.
            s->isImported = false;
            return true;
        }
    }
    return false;
}

std::shared_ptr<Snippet> SnippetLibrary::findById (int id)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
            return s;
    }
    return nullptr;
}

int SnippetLibrary::indexOfId (int id) const
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (size_t i = 0; i < snippets.size(); ++i)
    {
        if (snippets[i]->id == id)
            return static_cast<int> (i);
    }
    return -1;
}

std::vector<std::shared_ptr<Snippet>> SnippetLibrary::snapshot() const
{
    const std::lock_guard<std::mutex> lock (mutex);
    return snippets;
}

int SnippetLibrary::numSnippets() const
{
    const std::lock_guard<std::mutex> lock (mutex);
    return static_cast<int> (snippets.size());
}

bool SnippetLibrary::setSnippetDryAudio (int id, std::shared_ptr<const juce::AudioBuffer<float>> dryAudio)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->dryAudio = std::move (dryAudio);
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::markDrySaved (int id, const juce::String& dryPath)
{
    const std::lock_guard<std::mutex> lock (mutex);
    for (auto& s : snippets)
    {
        if (s->id == id)
        {
            s->dryPath = dryPath;
            return true;
        }
    }
    return false;
}

bool SnippetLibrary::write24BitWav (const juce::AudioBuffer<float>& audio,
                                    double sampleRate,
                                    const juce::File& file,
                                    juce::String& outError)
{
    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0 || sampleRate <= 0.0)
    {
        outError = "No audio data to write.";
        return false;
    }

    auto parent = file.getParentDirectory();
    if (! parent.isDirectory() && ! parent.createDirectory())
    {
        outError = "Could not create folder: " + parent.getFullPathName();
        return false;
    }

    juce::TemporaryFile temp (file);
    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> stream (temp.getFile().createOutputStream());
        if (stream == nullptr)
        {
            outError = "Could not open file for writing: " + file.getFullPathName();
            return false;
        }

        auto* rawStream = stream.get();
        std::unique_ptr<juce::AudioFormatWriter> writer (wavFormat.createWriterFor (
            rawStream, sampleRate, static_cast<unsigned int> (audio.getNumChannels()), 24, {}, 0));
        if (writer == nullptr)
        {
            outError = "Could not create 24-bit WAV writer.";
            return false;
        }

        stream.release();
        if (! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
        {
            outError = "Failed to write dry audio data.";
            return false;
        }
    }

    if (! temp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not finalise dry audio file: " + file.getFullPathName();
        return false;
    }

    return true;
}

std::shared_ptr<juce::AudioBuffer<float>> SnippetLibrary::loadDryAudio (const Snippet& snippet,
                                                                        double* outSampleRate,
                                                                        juce::String& outError)
{
    if (snippet.dryAudio != nullptr && snippet.dryAudio->getNumSamples() > 0)
    {
        if (outSampleRate != nullptr)
            *outSampleRate = snippet.sampleRate;
        auto copy = std::make_shared<juce::AudioBuffer<float>> (snippet.dryAudio->getNumChannels(),
                                                                snippet.dryAudio->getNumSamples());
        for (int ch = 0; ch < copy->getNumChannels(); ++ch)
            copy->copyFrom (ch, 0, *snippet.dryAudio, ch, 0, copy->getNumSamples());
        return copy;
    }

    if (snippet.dryPath.isEmpty())
    {
        outError = "No dry audio available for this snippet.";
        return nullptr;
    }

    juce::File dryFile (snippet.dryPath);
    if (! dryFile.existsAsFile())
    {
        outError = "Dry audio file is missing: " + dryFile.getFullPathName();
        return nullptr;
    }

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (dryFile));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
    {
        outError = "Could not decode dry audio file.";
        return nullptr;
    }

    const int numChannels = static_cast<int> (reader->numChannels);
    const int numSamples = static_cast<int> (juce::jmin<int64_t> (reader->lengthInSamples, 1800LL * 192000LL));
    auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, numSamples);
    if (! reader->read (buffer.get(), 0, numSamples, 0, true, true))
    {
        outError = "Failed to read dry audio samples.";
        return nullptr;
    }

    if (outSampleRate != nullptr)
        *outSampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : snippet.sampleRate;
    return buffer;
}

bool SnippetLibrary::saveSnippetToFolder (const Snippet& snippet,
                                          const juce::File& folder,
                                          juce::String& outPath,
                                          juce::String& outError,
                                          juce::String* outDryPath) const
{
    if (snippet.audio == nullptr)
    {
        outError = "Snippet has no audio data.";
        return false;
    }

    if (! folder.isDirectory() && ! folder.createDirectory())
    {
        outError = "Could not create folder: " + folder.getFullPathName();
        return false;
    }

    auto base = sanitizeForFilename (snippet.name);
    auto timestamp = snippet.creationTime;
    auto stamp = timestamp.formatted ("%Y%m%d-%H%M%S");

    juce::File audioFile = folder.getChildFile (juce::String (base) + "-" + juce::String (snippet.id) + "-" + stamp + ".wav");
    int suffix = 1;
    while (audioFile.existsAsFile())
    {
        audioFile = folder.getChildFile (juce::String (base) + "-" + juce::String (snippet.id) + "-" + stamp + "-" + juce::String (suffix++) + ".wav");
    }

    {
        juce::WavAudioFormat wavFormat;
        std::unique_ptr<juce::FileOutputStream> stream (audioFile.createOutputStream());
        if (stream == nullptr)
        {
            outError = "Could not open file for writing: " + audioFile.getFullPathName();
            return false;
        }

        auto* rawStream = stream.get();
        std::unique_ptr<juce::AudioFormatWriter> writer (wavFormat.createWriterFor (rawStream,
                                                                                    snippet.sampleRate,
                                                                                    static_cast<unsigned int> (snippet.numChannels),
                                                                                    16,
                                                                                    {},
                                                                                    0));
        if (writer == nullptr)
        {
            outError = "Could not create WAV writer.";
            return false;
        }

        // createWriterFor does not take the stream on failure, so hand
        // ownership over only once the writer exists.
        stream.release();

        if (! writer->writeFromAudioSampleBuffer (*snippet.audio, 0, snippet.audio->getNumSamples()))
        {
            outError = "Failed to write audio data.";
            return false;
        }
    }

    Snippet snippetForMeta = snippet;
    if (snippet.dryAudio != nullptr && snippet.dryAudio->getNumSamples() > 0)
    {
        auto dryFolder = folder.getChildFile ("dry");
        auto dryFile = dryFolder.getChildFile (audioFile.getFileNameWithoutExtension() + "-dry.wav");
        juce::String dryError;
        if (write24BitWav (*snippet.dryAudio, snippet.sampleRate, dryFile, dryError))
        {
            snippetForMeta.dryPath = dryFile.getFullPathName();
            if (outDryPath != nullptr)
                *outDryPath = snippetForMeta.dryPath;
        }
    }

    auto jsonFile = audioFile.getSiblingFile (audioFile.getFileNameWithoutExtension() + ".json");
    if (! writeMetadataFile (snippetForMeta, jsonFile))
    {
        outError = "Could not write metadata sidecar: " + jsonFile.getFullPathName();
        return false;
    }

    outPath = audioFile.getFullPathName();
    return true;
}

bool SnippetLibrary::loadFromFolder (const juce::File& folder, juce::String& outError)
{
    if (! folder.isDirectory())
    {
        outError = "Folder does not exist: " + folder.getFullPathName();
        return false;
    }

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    auto wavFiles = folder.findChildFiles (juce::File::findFiles, false, "*.wav");
    if (wavFiles.isEmpty())
        return true;

    // Snapshot already-loaded paths and the current max id so we can skip
    // duplicates and avoid assigning new ids that collide with existing ones.
    juce::StringArray existingPaths;
    int maxExistingId = 0;
    {
        const std::lock_guard<std::mutex> lock (mutex);
        for (const auto& s : snippets)
        {
            if (s->savedPath.isNotEmpty())
                existingPaths.addIfNotAlreadyThere (s->savedPath);
            maxExistingId = juce::jmax (maxExistingId, s->id);
        }
    }

    int loaded = 0;
    int maxAssignedId = maxExistingId;

    for (const auto& audioFile : wavFiles)
    {
        const auto fullPath = audioFile.getFullPathName();
        if (existingPaths.contains (fullPath))
            continue;

        std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (audioFile));
        if (reader == nullptr)
            continue;

        const int numChannels = static_cast<int> (reader->numChannels);
        const int numSamples  = static_cast<int> (reader->lengthInSamples);
        if (numChannels <= 0 || numSamples <= 0)
            continue;

        auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, numSamples);
        if (! reader->read (buffer.get(), 0, numSamples, 0, true, true))
            continue;

        // Read the sidecar JSON if it exists. Missing or malformed JSON is
        // non-fatal: we just fall back to defaults.
        juce::String name = audioFile.getFileNameWithoutExtension();
        juce::String comments;
        int idFromJson = 0;
        juce::Time creationTime;
        bool hasJson = false;
        juce::String key;
        float keyConfidence = 0.0f;
        juce::StringArray detectedNotes;
        std::vector<Snippet::MelodyNote> melody;
        juce::String color;
        float gainDb = 0.0f;
        bool favourite = false;
        juce::String dryPath;

        auto jsonFile = audioFile.getSiblingFile (audioFile.getFileNameWithoutExtension() + ".json");
        if (jsonFile.existsAsFile())
        {
            auto jsonContent = jsonFile.loadFileAsString();
            auto parsed = juce::JSON::parse (jsonContent);
            if (auto* obj = parsed.getDynamicObject())
            {
                hasJson = true;
                auto nameFromJson = obj->getProperty ("name").toString();
                if (nameFromJson.isNotEmpty())
                    name = nameFromJson;
                comments = obj->getProperty ("comments").toString();
                idFromJson = static_cast<int> (obj->getProperty ("id"));
                key = obj->getProperty ("key").toString();
                keyConfidence = static_cast<float> (obj->getProperty ("keyConfidence"));
                color = obj->getProperty ("color").toString();
                // Old sidecars won't have gainDb; missing field is 0 dB.
                gainDb = static_cast<float> (obj->getProperty ("gainDb"));
                // Old sidecars won't have favourite; missing field is false.
                favourite = static_cast<bool> (obj->getProperty ("favourite"));

                // Old sidecars won't have this; missing field is fine.
                if (auto* notesArray = obj->getProperty ("notes").getArray())
                {
                    for (const auto& n : *notesArray)
                        detectedNotes.add (n.toString());
                }

                // Old sidecars won't have a melody; missing field is fine.
                if (auto* melodyArray = obj->getProperty ("melody").getArray())
                {
                    for (const auto& entry : *melodyArray)
                    {
                        if (auto* noteObj = entry.getDynamicObject())
                        {
                            Snippet::MelodyNote note;
                            note.startSample   = static_cast<int64_t> (static_cast<double> (noteObj->getProperty ("startSample")));
                            note.lengthSamples = static_cast<int64_t> (static_cast<double> (noteObj->getProperty ("lengthSamples")));
                            note.midi          = static_cast<int> (noteObj->getProperty ("midi"));
                            note.cents         = static_cast<float> (noteObj->getProperty ("cents"));
                            melody.push_back (note);
                        }
                    }
                }

                auto createdAtStr = obj->getProperty ("createdAt").toString();
                if (createdAtStr.isNotEmpty())
                {
                    auto parsedTime = juce::Time::fromISO8601 (createdAtStr);
                    if (parsedTime.toMilliseconds() > 0)
                        creationTime = parsedTime;
                }

                auto dryRel = obj->getProperty ("dryFile").toString().trim();
                if (dryRel.isNotEmpty() && ! dryRel.contains ("..") && ! dryRel.startsWith ("/")
                    && ! dryRel.contains ("\\") && ! dryRel.contains (":"))
                {
                    auto resolvedDry = folder.getChildFile (dryRel);
                    if (resolvedDry.isAChildOf (folder) && resolvedDry.existsAsFile())
                        dryPath = resolvedDry.getFullPathName();
                }
            }
        }

        auto snippet = std::make_shared<Snippet>();
        snippet->audio        = buffer;
        snippet->dryPath      = dryPath;
        snippet->sampleRate   = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
        snippet->numChannels  = numChannels;
        snippet->numSamples   = numSamples;
        snippet->name         = name;
        snippet->comments     = comments;
        snippet->savedPath    = fullPath;
        snippet->creationTime = (hasJson && creationTime.toMilliseconds() > 0)
                                    ? creationTime
                                    : juce::Time::getCurrentTime();
        snippet->peaks        = computePeaks (*buffer, peaksPerSnippet);
        snippet->key          = key;
        snippet->keyConfidence = keyConfidence;
        snippet->detectedNotes = detectedNotes;
        snippet->color        = color;
        snippet->gainDb       = juce::jlimit (-24.0f, 24.0f, gainDb);
        snippet->favourite    = favourite;
        snippet->melody       = std::move (melody);

        {
            const std::lock_guard<std::mutex> lock (mutex);
            snippet->id = (hasJson && idFromJson > 0) ? idFromJson : nextId++;
            maxAssignedId = juce::jmax (maxAssignedId, snippet->id);
            snippets.push_back (snippet);
        }

        existingPaths.addIfNotAlreadyThere (fullPath);
        ++loaded;
    }

    // Make sure future addSnippet() calls don't collide with anything we
    // just pulled in from disk.
    {
        const std::lock_guard<std::mutex> lock (mutex);
        if (nextId <= maxAssignedId)
            nextId = maxAssignedId + 1;
    }

    if (loaded == 0)
    {
        outError = "Found " + juce::String (wavFiles.size())
                 + " WAV file(s) in the folder but could not decode any of them.";
        return false;
    }

    return true;
}

bool SnippetLibrary::persistMetadata (int id)
{
    std::shared_ptr<Snippet> snippet;
    {
        const std::lock_guard<std::mutex> lock (mutex);
        for (auto& s : snippets)
        {
            if (s->id == id)
            {
                snippet = s;
                break;
            }
        }
    }

    if (snippet == nullptr || snippet->savedPath.isEmpty())
        return false;

    // An imported snippet's savedPath points at an external file; writing a
    // sidecar next to it would litter the user's source folder.
    if (snippet->isImported)
        return false;

    juce::File audioFile (snippet->savedPath);
    auto jsonFile = audioFile.getSiblingFile (audioFile.getFileNameWithoutExtension() + ".json");
    return writeMetadataFile (*snippet, jsonFile);
}

bool SnippetLibrary::deleteSavedFiles (const Snippet& snippet)
{
    if (snippet.savedPath.isEmpty())
        return false;

    // Never delete an imported snippet's source file or its sibling sidecar;
    // the app does not own the external file.
    if (snippet.isImported)
        return false;

    bool anyDeleted = false;
    juce::File audioFile (snippet.savedPath);
    if (audioFile.existsAsFile())
        anyDeleted = audioFile.deleteFile() || anyDeleted;

    auto jsonFile = audioFile.getSiblingFile (audioFile.getFileNameWithoutExtension() + ".json");
    if (jsonFile.existsAsFile())
        anyDeleted = jsonFile.deleteFile() || anyDeleted;

    if (snippet.dryPath.isNotEmpty())
    {
        juce::File dryFile (snippet.dryPath);
        auto libraryFolder = audioFile.getParentDirectory();
        if (dryFile.existsAsFile() && dryFile.isAChildOf (libraryFolder))
            anyDeleted = dryFile.deleteFile() || anyDeleted;
    }

    return anyDeleted;
}

bool SnippetLibrary::writeMetadataFile (const Snippet& snippet, const juce::File& jsonFile)
{
    auto* meta = new juce::DynamicObject();
    meta->setProperty ("id", snippet.id);
    meta->setProperty ("name", snippet.name);
    meta->setProperty ("comments", snippet.comments);
    meta->setProperty ("sampleRate", snippet.sampleRate);
    meta->setProperty ("numChannels", snippet.numChannels);
    meta->setProperty ("numSamples", static_cast<double> (snippet.numSamples));
    meta->setProperty ("durationSeconds", snippet.sampleRate > 0.0 ? snippet.numSamples / snippet.sampleRate : 0.0);
    meta->setProperty ("createdAt", snippet.creationTime.toISO8601 (true));
    meta->setProperty ("audioFile", jsonFile.getSiblingFile (jsonFile.getFileNameWithoutExtension() + ".wav").getFileName());
    meta->setProperty ("format", "WAV 16-bit PCM");
    if (snippet.dryPath.isNotEmpty())
    {
        juce::File dryFile (snippet.dryPath);
        auto parentFolder = jsonFile.getParentDirectory();
        if (dryFile.isAChildOf (parentFolder))
            meta->setProperty ("dryFile", dryFile.getRelativePathFrom (parentFolder).replaceCharacter ('\\', '/'));
    }
    if (snippet.key.isNotEmpty())
    {
        meta->setProperty ("key", snippet.key);
        meta->setProperty ("keyConfidence", snippet.keyConfidence);
    }
    if (snippet.detectedNotes.size() > 0)
    {
        juce::Array<juce::var> notesVar;
        for (const auto& n : snippet.detectedNotes)
            notesVar.add (n);
        meta->setProperty ("notes", notesVar);
    }
    if (snippet.color.isNotEmpty())
        meta->setProperty ("color", snippet.color);

    // Always written (including 0 dB) so the sidecar round-trips the trim.
    meta->setProperty ("gainDb", snippet.gainDb);
    // Always written so the sidecar round-trips the favourite flag.
    meta->setProperty ("favourite", snippet.favourite);

    // Extracted melody (0054): written only when one was analysed.
    if (! snippet.melody.empty())
    {
        juce::Array<juce::var> melodyVar;
        melodyVar.ensureStorageAllocated (static_cast<int> (snippet.melody.size()));
        for (const auto& note : snippet.melody)
        {
            auto* noteObj = new juce::DynamicObject();
            noteObj->setProperty ("startSample", static_cast<double> (note.startSample));
            noteObj->setProperty ("lengthSamples", static_cast<double> (note.lengthSamples));
            noteObj->setProperty ("midi", note.midi);
            noteObj->setProperty ("cents", note.cents);
            melodyVar.add (juce::var (noteObj));
        }
        meta->setProperty ("melody", melodyVar);
    }

    // Own the DynamicObject before any early return so it can't leak, then
    // write to a temp file beside the sidecar and rename it into place, so a
    // failed save can never delete the previous metadata or leave a
    // truncated JSON behind.
    juce::var metaVar (meta);

    juce::TemporaryFile temp (jsonFile);
    {
        juce::FileOutputStream stream (temp.getFile());
        if (stream.failedToOpen())
            return false;

        juce::JSON::writeToStream (stream, metaVar, true);
        stream.flush();

        if (! stream.getStatus().wasOk())
            return false;
    }

    return temp.overwriteTargetFileWithTemporary();
}

std::vector<float> SnippetLibrary::computePeaks (const juce::AudioBuffer<float>& audio, int numBuckets)
{
    std::vector<float> result (static_cast<size_t> (numBuckets), 0.0f);
    if (numBuckets <= 0 || audio.getNumSamples() <= 0)
        return result;

    const int totalSamples = audio.getNumSamples();
    const int numChannels = audio.getNumChannels();
    const double samplesPerBucket = static_cast<double> (totalSamples) / static_cast<double> (numBuckets);

    for (int bucket = 0; bucket < numBuckets; ++bucket)
    {
        const int startSample = static_cast<int> (std::floor (bucket * samplesPerBucket));
        int endSample = static_cast<int> (std::floor ((bucket + 1) * samplesPerBucket));
        if (endSample <= startSample)
            endSample = startSample + 1;
        if (endSample > totalSamples)
            endSample = totalSamples;

        float peak = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* data = audio.getReadPointer (ch);
            for (int i = startSample; i < endSample; ++i)
            {
                const float v = std::abs (data[i]);
                if (v > peak)
                    peak = v;
            }
        }

        result[static_cast<size_t> (bucket)] = juce::jlimit (0.0f, 1.0f, peak);
    }

    return result;
}

juce::StringArray SnippetLibrary::supportedExportExtensions()
{
    juce::StringArray extensions;
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    // Lossless first (WAV is the library's native format), then the
    // alternatives. Ogg is intentionally omitted: it is lossy and its
    // quality index would need a separate UI decision.
    for (const auto* ext : { ".wav", ".aiff", ".flac" })
        if (formatManager.findFormatForFileExtension (ext) != nullptr)
            extensions.add (ext);

    return extensions;
}

bool SnippetLibrary::exportSnippetToFile (const Snippet& snippet,
                                          const juce::File& file,
                                          bool applyGain,
                                          juce::String& outError)
{
    if (snippet.audio == nullptr || snippet.audio->getNumSamples() <= 0)
    {
        outError = "Snippet has no audio data.";
        return false;
    }

    const auto extension = file.getFileExtension();
    if (extension.isEmpty())
    {
        outError = "Choose a file name with an extension (e.g. .wav, .flac, .aiff).";
        return false;
    }

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();
    auto* format = formatManager.findFormatForFileExtension (extension);
    if (format == nullptr)
    {
        outError = "Unsupported export format: " + extension;
        return false;
    }

    const int numChannels = juce::jmax (1, snippet.audio->getNumChannels());
    const double sampleRate = snippet.sampleRate > 0.0 ? snippet.sampleRate : 44100.0;

    juce::TemporaryFile temp (file);
    std::unique_ptr<juce::FileOutputStream> stream (temp.getFile().createOutputStream());
    if (stream == nullptr)
    {
        outError = "Could not open file for writing: " + file.getFullPathName();
        return false;
    }

    // 16-bit PCM is valid for every lossless format we expose and matches
    // the library's own saves.
    auto* rawStream = stream.get();
    std::unique_ptr<juce::AudioFormatWriter> writer (format->createWriterFor (
        rawStream,
        sampleRate,
        static_cast<unsigned int> (numChannels),
        16,
        {},
        0));

    if (writer == nullptr)
    {
        outError = "Could not create a " + extension + " writer for these settings.";
        return false;
    }

    // createWriterFor does not take the stream on failure, so hand
    // ownership over only once the writer exists.
    stream.release();

    bool wrote = false;

    if (applyGain && snippet.gainDb != 0.0f)
    {
        // Bake the non-destructive trim into the export.
        juce::AudioBuffer<float> gained (*snippet.audio);
        gained.applyGain (juce::Decibels::decibelsToGain (snippet.gainDb));
        wrote = writer->writeFromAudioSampleBuffer (gained, 0, gained.getNumSamples());
    }
    else
    {
        wrote = writer->writeFromAudioSampleBuffer (*snippet.audio, 0, snippet.audio->getNumSamples());
    }

    // Destroy the writer to flush and close the file before checking it.
    writer.reset();

    if (! wrote)
    {
        outError = "Failed to write audio data.";
        return false;
    }

    if (! temp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not replace the export file: " + file.getFullPathName();
        return false;
    }

    return true;
}

int SnippetLibrary::importAudioFile (const juce::File& file, juce::String& outError)
{
    if (! file.existsAsFile())
    {
        outError = "File not found: " + file.getFileName();
        return -1;
    }

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    return addFromReader (std::unique_ptr<juce::AudioFormatReader> (formatManager.createReaderFor (file)),
                          file.getFileNameWithoutExtension(),
                          file.getFullPathName(),
                          outError);
}

int SnippetLibrary::importAudioFromStream (std::unique_ptr<juce::InputStream> stream,
                                           const juce::String& displayName,
                                           const juce::String& sourceKey,
                                           juce::String& outError)
{
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    // createReaderFor takes ownership of the stream; a failed open
    // destroys it.
    return addFromReader (std::unique_ptr<juce::AudioFormatReader> (
                              formatManager.createReaderFor (std::move (stream))),
                          displayName,
                          sourceKey,
                          outError);
}

int SnippetLibrary::addFromReader (std::unique_ptr<juce::AudioFormatReader> reader,
                                   const juce::String& displayName,
                                   const juce::String& sourceKey,
                                   juce::String& outError)
{
    if (reader == nullptr)
    {
        outError = "Unsupported or corrupt audio file: " + displayName;
        return -1;
    }

    if (sourceKey.isNotEmpty())
    {
        const std::lock_guard<std::mutex> lock (mutex);
        for (const auto& s : snippets)
            if (s->savedPath == sourceKey)
            {
                outError = "Already imported: " + displayName;
                return -1;
            }
    }

    const int numChannels = static_cast<int> (reader->numChannels);
    const auto numSamples = reader->lengthInSamples;
    const double sampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;

    if (numChannels <= 0 || numSamples <= 0)
    {
        outError = "Audio file has no samples: " + displayName;
        return -1;
    }

    // Bound the decode at 30 minutes so a malformed reader can't ask for
    // an unbounded buffer.
    const auto maxSamples = static_cast<juce::int64> (sampleRate * 60.0 * 30.0);
    if (numSamples > maxSamples)
    {
        outError = "Audio file is too long (over 30 minutes): " + displayName;
        return -1;
    }

    auto buffer = std::make_shared<juce::AudioBuffer<float>> (numChannels, static_cast<int> (numSamples));
    if (! reader->read (buffer.get(), 0, static_cast<int> (numSamples), 0, true, true))
    {
        outError = "Could not decode: " + displayName;
        return -1;
    }

    auto snippet = addSnippet (std::move (buffer), sampleRate, displayName);
    if (snippet == nullptr)
    {
        outError = "Could not add: " + displayName;
        return -1;
    }

    // Track the source so re-importing is a no-op. The library never
    // writes over an imported file: savedPath only enables duplicate
    // detection and "Reveal".
    if (sourceKey.isNotEmpty())
    {
        const std::lock_guard<std::mutex> lock (mutex);
        snippet->savedPath = sourceKey;
        snippet->isImported = true;
    }

    return snippet->id;
}
