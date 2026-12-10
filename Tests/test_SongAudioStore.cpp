#include "TestRunner.h"
#include "SongAudioStore.h"

namespace
{
juce::File makeTempRoot()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                   .getChildFile ("bp-songaudio-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    dir.createDirectory();
    return dir;
}

juce::AudioBuffer<float> makeTone (int samples, int channels)
{
    juce::AudioBuffer<float> buffer (channels, samples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < samples; ++i)
            buffer.setSample (ch, i, 0.25f * std::sin (2.0 * juce::MathConstants<double>::pi * 220.0 * i / 48000.0));
    return buffer;
}
} // namespace

BP_TEST (SongAudioStore_writesAndLoadsTakes)
{
    const auto root = makeTempRoot();
    SongAudioStore store (root);
    const auto audio = makeTone (4800, 2);
    juce::String relative, error;
    BP_CHECK (store.writeTake ("song1", "s1", "t1", audio, 48000.0, relative, error));
    BP_CHECK (relative == "takes/s1-t1.wav");
    BP_CHECK (store.resolveTakeFile ("song1", relative).existsAsFile());
    BP_CHECK (store.getSongBytes ("song1") > 0);

    SongTake take;
    take.file = relative;
    take.lengthSamples = audio.getNumSamples();
    take.sampleRate = 48000.0;
    take.bars = 1;
    std::shared_ptr<juce::AudioBuffer<float>> loaded;
    double rate = 0.0;
    std::vector<float> peaks;
    BP_CHECK (store.loadTake ("song1", take, 48000.0, loaded, rate, peaks, error));
    BP_CHECK (loaded != nullptr);
    if (loaded != nullptr)
    {
        BP_CHECK_EQ (loaded->getNumSamples(), 4800);
        BP_CHECK_EQ (loaded->getNumChannels(), 2);
        BP_CHECK_NEAR (loaded->getSample (1, 100), audio.getSample (1, 100), 0.001);
        BP_CHECK (! peaks.empty());
    }
    BP_CHECK_NEAR (rate, 48000.0, 0.001);

    // A different session rate resamples on load.
    std::shared_ptr<juce::AudioBuffer<float>> resampled;
    BP_CHECK (store.loadTake ("song1", take, 24000.0, resampled, rate, peaks, error));
    BP_CHECK (resampled != nullptr);
    if (resampled != nullptr)
        BP_CHECK (std::abs (resampled->getNumSamples() - 2400) <= 2);
    BP_CHECK_NEAR (rate, 24000.0, 0.001);

    BP_CHECK (store.deleteTake ("song1", take));
    BP_CHECK (! store.resolveTakeFile ("song1", relative).existsAsFile());
    BP_CHECK (store.deleteSongFolder ("song1"));
    BP_CHECK (! store.getSongFolder ("song1").exists());

    root.deleteRecursively();
}

BP_TEST (SongAudioStore_rejectsUnsafePaths)
{
    const auto root = makeTempRoot();
    SongAudioStore store (root);
    BP_CHECK (store.resolveTakeFile ("song1", "../x.wav") == juce::File());
    BP_CHECK (store.resolveTakeFile ("song1", "takes/../../x.wav") == juce::File());
    BP_CHECK (store.resolveTakeFile ("song1", "C:/x.wav") == juce::File());
    BP_CHECK (store.resolveTakeFile ("song1", "takes\\x.wav") == juce::File());
    BP_CHECK (store.resolveTakeFile ("song1", "takes/x.txt") == juce::File());
    BP_CHECK (store.resolveTakeFile ("", "takes/x.wav") == juce::File());

    SongTake bad;
    bad.file = "../escape.wav";
    bad.lengthSamples = 10;
    bad.sampleRate = 48000.0;
    std::shared_ptr<juce::AudioBuffer<float>> audio;
    double rate = 0.0;
    std::vector<float> peaks;
    juce::String error;
    BP_CHECK (! store.loadTake ("song1", bad, 48000.0, audio, rate, peaks, error));
    BP_CHECK (! store.deleteSongFolder ("")); // false, never touches the root
    BP_CHECK (root.exists());

    root.deleteRecursively();
}