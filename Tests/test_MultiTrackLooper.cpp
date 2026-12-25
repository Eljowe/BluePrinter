#include "TestRunner.h"
#include "MultiTrackLooper.h"

namespace
{
juce::AudioBuffer<float> makeConstantBuffer (int channels, int samples, float value)
{
    juce::AudioBuffer<float> buf (channels, samples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < samples; ++i)
            buf.setSample (ch, i, value);
    return buf;
}
} // namespace

BP_TEST (MultiTrackLooper_recordsOneBarOnNextDownbeatAndLoopsSynced)
{
    MultiTrackLooper looper;
    looper.prepare (48000.0, 16);
    looper.setLaneLengthBars (0, 1);

    const int samplesPerBar = 400; // fast synthetic bar for unit testing
    auto input = makeConstantBuffer (2, 200, 0.5f);
    juce::AudioBuffer<float> mixOut (2, 200);

    // Arm lane 0 mid-bar (pos 200..400): stays ArmedRec until bar boundary 400.
    looper.triggerLaneRecord (0);
    mixOut.clear();
    looper.processBlock (input, mixOut, 200, 200, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::ArmedRec));

    // Bar 1 (pos 400..800): captures 400 samples of 0.5f, then auto-switches to Playing.
    mixOut.clear();
    looper.processBlock (input, mixOut, 200, 400, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Recording));

    mixOut.clear();
    looper.processBlock (input, mixOut, 200, 600, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Playing));
    BP_CHECK_EQ (looper.getLaneStatus (0).lengthSamples, 400);

    // Bar 2 (pos 800..1000): plays back 0.5f into mixOut.
    auto silence = makeConstantBuffer (2, 200, 0.0f);
    mixOut.clear();
    looper.processBlock (silence, mixOut, 200, 800, samplesPerBar);
    BP_CHECK_NEAR (mixOut.getSample (0, 0), 0.5f, 0.001f);
    BP_CHECK_NEAR (mixOut.getSample (1, 199), 0.5f, 0.001f);
}

BP_TEST (MultiTrackLooper_overdubsMutesAndClearsIndependently)
{
    MultiTrackLooper looper;
    looper.prepare (48000.0, 16);
    looper.setLaneLengthBars (0, 1);

    const int samplesPerBar = 200;
    auto inputA = makeConstantBuffer (2, 200, 0.25f);
    auto inputB = makeConstantBuffer (2, 200, 0.25f);
    juce::AudioBuffer<float> mixOut (2, 200);

    // Record bar 0 (pos 0..200) -> Playing at end of block.
    looper.triggerLaneRecord (0);
    mixOut.clear();
    looper.processBlock (inputA, mixOut, 200, 0, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Playing));

    // Queue overdub -> starts at bar 1 (pos 200), adds 0.25 -> total 0.50.
    looper.triggerLaneRecord (0);
    mixOut.clear();
    looper.processBlock (inputB, mixOut, 200, 200, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Overdubbing));

    // Exit overdub on bar 2 (pos 400) -> plays back summed 0.50.
    looper.triggerLaneRecord (0);
    auto silence = makeConstantBuffer (2, 200, 0.0f);
    mixOut.clear();
    looper.processBlock (silence, mixOut, 200, 400, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Playing));
    BP_CHECK_NEAR (mixOut.getSample (0, 0), 0.5f, 0.001f);

    // Clear lane -> Empty.
    looper.clearLane (0);
    mixOut.clear();
    looper.processBlock (silence, mixOut, 200, 600, samplesPerBar);
    BP_CHECK_EQ (static_cast<int> (looper.getLaneStatus (0).state),
                 static_cast<int> (MultiTrackLooper::LaneState::Empty));
    BP_CHECK_NEAR (mixOut.getSample (0, 0), 0.0f, 0.001f);
}
