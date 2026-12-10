#include "TestRunner.h"
#include "SongCapture.h"

BP_TEST (SongCapture_armsWritesAndAutoStops)
{
    SongCapture capture;
    capture.armNow (100, 0);
    BP_CHECK (capture.isCaptureArmed());
    BP_CHECK (capture.isRecording());

    juce::AudioBuffer<float> dest (1, 256);
    dest.clear();
    juce::AudioBuffer<float> source (1, 256);
    for (int i = 0; i < source.getNumSamples(); ++i)
        source.setSample (0, i, 1.0f);

    capture.captureBlock (dest, 256, source, 40, 0);
    BP_CHECK_EQ (capture.getWritePos(), static_cast<int64_t> (40));
    BP_CHECK_NEAR (dest.getSample (0, 0), 1.0f, 0.001f);
    BP_CHECK_NEAR (dest.getSample (0, 39), 1.0f, 0.001f);

    capture.captureBlock (dest, 256, source, 60, 0);
    BP_CHECK_EQ (capture.getWritePos(), static_cast<int64_t> (100));
    BP_CHECK (! capture.isCaptureArmed());
    BP_CHECK (capture.consumeAutoStop());
    BP_CHECK (! capture.consumeAutoStop());
}

BP_TEST (SongCapture_skipsLatencyAndSupportsCountIn)
{
    SongCapture capture;
    capture.armNow (10, 3); // skip the first 3 source frames
    BP_CHECK_EQ (capture.getSourceSkipRemaining(), static_cast<int64_t> (3));

    juce::AudioBuffer<float> dest (1, 32);
    dest.clear();
    juce::AudioBuffer<float> source (1, 32);
    for (int i = 0; i < source.getNumSamples(); ++i)
        source.setSample (0, i, static_cast<float> (i + 1));

    capture.captureBlock (dest, 32, source, 4, 3);
    BP_CHECK_NEAR (dest.getSample (0, 0), 4.0f, 0.001f);

    capture.armCountIn (16, 4);
    BP_CHECK (capture.isPreRollActive());
    BP_CHECK (! capture.isCaptureArmed());
    capture.beginCapture();
    BP_CHECK (! capture.isPreRollActive());
    BP_CHECK (capture.isCaptureArmed());
    BP_CHECK_EQ (capture.getWritePos(), static_cast<int64_t> (0));

    capture.stop();
    BP_CHECK (! capture.isActive());
    capture.cancel();
    BP_CHECK_EQ (capture.getWritePos(), static_cast<int64_t> (0));
    BP_CHECK_EQ (capture.getTarget(), static_cast<int64_t> (0));
}

BP_TEST (SongCapture_clampsToBufferCapacity)
{
    SongCapture capture;
    capture.armNow (1000, 0);
    juce::AudioBuffer<float> dest (1, 64);
    dest.clear();
    juce::AudioBuffer<float> source (1, 128);
    source.clear();

    capture.captureBlock (dest, 64, source, 128, 0);
    BP_CHECK_EQ (capture.getWritePos(), static_cast<int64_t> (64));
    BP_CHECK (capture.isCaptureArmed()); // target not reached, buffer full
}