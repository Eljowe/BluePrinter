#include "SongAudioStore.h"

#include <algorithm>

#include "Resampler.h"
#include "SnippetLibrary.h"

namespace
{
juce::File defaultRoot()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Retrokielto")
               .getChildFile ("Songs");
}

bool isSafeRelativeTake (const juce::String& file)
{
    if (file.isEmpty() || file.length() > 160 || file.contains ("..")
        || file.startsWith ("/") || file.contains ("\\") || file.contains (":"))
        return false;
    if (! file.startsWith ("takes/") || ! file.endsWithIgnoreCase (".wav"))
        return false;
    for (auto c : file)
    {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                     || (c >= '0' && c <= '9') || c == '_' || c == '-'
                     || c == '/' || c == '.';
        if (! ok)
            return false;
    }
    return true;
}
} // namespace

SongAudioStore::SongAudioStore (juce::File rootFolder)
    : root (rootFolder.getFullPathName().isEmpty() ? defaultRoot() : std::move (rootFolder))
{
}

juce::File SongAudioStore::getRootFolder() const
{
    return root;
}

juce::File SongAudioStore::getSongFolder (const juce::String& songId) const
{
    const auto id = sanitiseId (songId);
    if (id.isEmpty())
        return {};
    const auto folder = root.getChildFile (id);
    return folder.isAChildOf (root) ? folder : juce::File();
}

juce::File SongAudioStore::getTakesFolder (const juce::String& songId) const
{
    const auto songFolder = getSongFolder (songId);
    return songFolder == juce::File() ? juce::File() : songFolder.getChildFile ("takes");
}

juce::File SongAudioStore::resolveTakeFile (const juce::String& songId,
                                            const juce::String& relativeFile) const
{
    if (! isSafeRelativeTake (relativeFile))
        return {};
    const auto songFolder = getSongFolder (songId);
    if (songFolder == juce::File())
        return {};
    const auto file = songFolder.getChildFile (relativeFile);
    return file.isAChildOf (songFolder) ? file : juce::File();
}

bool SongAudioStore::ensureSongFolder (const juce::String& songId, juce::String& outError) const
{
    const auto folder = getSongFolder (songId);
    if (folder == juce::File())
    {
        outError = "Invalid song id.";
        return false;
    }
    if (! folder.createDirectory())
    {
        outError = "Could not create the song folder: " + folder.getFullPathName();
        return false;
    }
    const auto takes = folder.getChildFile ("takes");
    if (! takes.createDirectory())
    {
        outError = "Could not create the take folder: " + takes.getFullPathName();
        return false;
    }
    return true;
}

bool SongAudioStore::writeTake (const juce::String& songId,
                                const juce::String& sectionId,
                                const juce::String& takeId,
                                const juce::AudioBuffer<float>& audio,
                                double sampleRate,
                                juce::String& outRelativeFile,
                                juce::String& outError) const
{
    outRelativeFile.clear();
    outError.clear();

    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0 || sampleRate <= 0.0)
    {
        outError = "The take has no audio.";
        return false;
    }
    if (! ensureSongFolder (songId, outError))
        return false;

    const auto safeSection = sanitiseId (sectionId);
    const auto safeTake = sanitiseId (takeId);
    if (safeSection.isEmpty() || safeTake.isEmpty())
    {
        outError = "Invalid take id.";
        return false;
    }

    const auto relative = "takes/" + safeSection + "-" + safeTake + ".wav";
    const auto finalFile = resolveTakeFile (songId, relative);
    if (finalFile == juce::File())
    {
        outError = "Invalid take path.";
        return false;
    }

    // Write to a temp file beside the target and rename it into place, so a
    // failed or interrupted write leaves the previous take intact instead of
    // deleting it up front and then producing a truncated file.
    juce::TemporaryFile temp (finalFile);

    {
        std::unique_ptr<juce::FileOutputStream> stream (temp.getFile().createOutputStream());
        if (stream == nullptr)
        {
            outError = "Could not open the take file for writing: " + finalFile.getFullPathName();
            return false;
        }

        juce::WavAudioFormat wav;
        auto* rawStream = stream.get();
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
            rawStream, sampleRate, static_cast<unsigned int> (audio.getNumChannels()),
            24, {}, 0));
        if (writer == nullptr)
        {
            outError = "Could not create a WAV writer.";
            return false;
        }

        // createWriterFor does not take the stream on failure, so hand
        // ownership over only once the writer exists.
        stream.release();

        if (! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
        {
            outError = "Could not write the take audio.";
            return false;
        }
    }

    if (! temp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not finalise the take file.";
        return false;
    }

    outRelativeFile = relative;
    return true;
}

bool SongAudioStore::writeDryTake (const juce::String& songId,
                                   const juce::String& sectionId,
                                   const juce::String& takeId,
                                   const juce::AudioBuffer<float>& audio,
                                   double sampleRate,
                                   juce::String& outRelativeFile,
                                   juce::String& outError) const
{
    outRelativeFile.clear();
    outError.clear();

    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0 || sampleRate <= 0.0)
    {
        outError = "The dry take has no audio.";
        return false;
    }
    if (! ensureSongFolder (songId, outError))
        return false;

    const auto safeSection = sanitiseId (sectionId);
    const auto safeTake = sanitiseId (takeId);
    if (safeSection.isEmpty() || safeTake.isEmpty())
    {
        outError = "Invalid take id.";
        return false;
    }

    const auto relative = "takes/" + safeSection + "-" + safeTake + "-dry.wav";
    const auto finalFile = resolveTakeFile (songId, relative);
    if (finalFile == juce::File())
    {
        outError = "Invalid dry take path.";
        return false;
    }

    if (! SnippetLibrary::write24BitWav (audio, sampleRate, finalFile, outError))
        return false;

    outRelativeFile = relative;
    return true;
}

bool SongAudioStore::loadTake (const juce::String& songId,
                               const SongTake& take,
                               double targetSampleRate,
                               std::shared_ptr<juce::AudioBuffer<float>>& outAudio,
                               double& outSampleRate,
                               std::vector<float>& outPeaks,
                               juce::String& outError) const
{
    outAudio.reset();
    outPeaks.clear();
    outError.clear();

    const auto file = resolveTakeFile (songId, take.file);
    if (file == juce::File() || ! file.existsAsFile())
    {
        outError = "The take file is missing.";
        return false;
    }

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
    {
        outError = "Could not read the take file.";
        return false;
    }

    const auto clampedLength = juce::jlimit (static_cast<juce::int64> (1),
                                             static_cast<juce::int64> (1000000000),
                                             reader->lengthInSamples);
    const int sourceSamples = static_cast<int> (clampedLength);
    juce::AudioBuffer<float> source (static_cast<int> (juce::jmax (1u, reader->numChannels)),
                                     sourceSamples);
    if (! reader->read (&source, 0, source.getNumSamples(), 0, true, true))
    {
        outError = "Could not decode the take audio.";
        return false;
    }

    const auto sourceRate = reader->sampleRate > 0.0 ? reader->sampleRate : targetSampleRate;
    auto resampled = Resampler::resample (source, sourceRate, targetSampleRate);
    if (resampled.getNumSamples() <= 0)
    {
        outError = "The take audio is empty.";
        return false;
    }

    outSampleRate = targetSampleRate > 0.0 ? targetSampleRate : sourceRate;
    outAudio = std::make_shared<juce::AudioBuffer<float>> (std::move (resampled));
    outPeaks = SnippetLibrary::computePeaks (*outAudio, 256);
    return true;
}

bool SongAudioStore::deleteTake (const juce::String& songId, const SongTake& take) const
{
    const auto file = resolveTakeFile (songId, take.file);
    const bool mainOk = file != juce::File() && (! file.existsAsFile() || file.deleteFile());
    if (take.dryFile.isNotEmpty())
    {
        const auto dry = resolveTakeFile (songId, take.dryFile);
        if (dry != juce::File() && dry.existsAsFile())
            dry.deleteFile();
    }
    return mainOk;
}

bool SongAudioStore::trashTake (const juce::String& songId, const SongTake& take) const
{
    const auto file = resolveTakeFile (songId, take.file);
    const auto songFolder = getSongFolder (songId);
    auto trash = songFolder.getChildFile ("trash");

    auto moveToTrash = [&trash] (const juce::File& src) -> bool
    {
        if (src == juce::File() || ! src.existsAsFile())
            return true;
        if (! trash.createDirectory())
            return false;
        auto target = trash.getChildFile (src.getFileName());
        int suffix = 1;
        while (target.existsAsFile())
            target = trash.getChildFile (src.getFileNameWithoutExtension()
                                         + "-" + juce::String (suffix++) + ".wav");
        return src.moveFileTo (target);
    };

    const bool mainOk = moveToTrash (file);
    if (take.dryFile.isNotEmpty())
        moveToTrash (resolveTakeFile (songId, take.dryFile));
    return mainOk;
}
bool SongAudioStore::deleteSongFolder (const juce::String& songId) const
{
    if (sanitiseId (songId).isEmpty())
        return false;
    const auto folder = getSongFolder (songId);
    if (folder == juce::File())
        return false;
    return ! folder.exists() || folder.deleteRecursively();
}

int64_t SongAudioStore::getSongBytes (const juce::String& songId) const
{
    const auto takes = getTakesFolder (songId);
    if (takes == juce::File() || ! takes.isDirectory())
        return 0;

    int64_t total = 0;
    for (const auto& file : takes.findChildFiles (juce::File::findFiles, false, "*.wav"))
        total += file.getSize();
    return total;
}

juce::String SongAudioStore::sanitiseId (const juce::String& raw, int maxChars)
{
    juce::String result;
    for (auto c : raw)
    {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                     || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (ok)
            result += c;
        if (result.length() >= maxChars)
            break;
    }
    return result;
}