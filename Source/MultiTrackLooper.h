#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cstdint>

// 4-lane clock-synced audio looper (0073) for Jam Mode.
// Lets guitarists/bassists layer up to 4 independent bar-aligned audio loops
// (e.g., Bass, Guitar, Lead, Texture) tightly locked to the master MIDI clock.
//
// Audio-thread contract:
//  - All 4 stereo buffers are preallocated in prepare() on the message thread.
//  - processBlock() performs ZERO allocations and ZERO blocking locks.
//  - Rec / Overdub / Play / Stop transitions quantize cleanly to the next bar
//    downbeat; Mute fires immediately with a ~5 ms linear gain ramp so techno
//    mute-drops are instant and click-free.
class MultiTrackLooper
{
public:
    static constexpr int maxLanes = 4;

    enum class LaneState : int
    {
        Empty       = 0,
        ArmedRec    = 1, // waiting for next bar downbeat to begin recording
        Recording   = 2, // capturing fresh lengthBars loop
        Playing     = 3, // looping synced to master clock
        Overdubbing = 4, // layering input onto existing loop
        Stopped     = 5  // has audio, paused
    };

    struct LaneStatus
    {
        LaneState state        = LaneState::Empty;
        int       lengthBars   = 4;
        int       lengthSamples = 0;
        bool      muted        = false;
        bool      queuedAction = false;
        float     gainDb       = 0.0f;
        float     level        = 0.0f;
    };

    MultiTrackLooper();

    // Message thread: preallocate 4 stereo buffers of `maxSecondsPerLane`.
    void prepare (double sampleRate, int maxSecondsPerLane = 32);
    void release();

    // Message thread controls.
    void setLaneLengthBars (int laneIndex, int bars); // 1, 2, 4, 8, or 16
    void setLaneGainDb     (int laneIndex, float db); // -60..+6
    void setLaneMuted      (int laneIndex, bool muted); // instant click-free mute

    // Quantized transport triggers (fire at the next bar downbeat):
    //  - Empty / Stopped -> ArmedRec (fresh capture of lengthBars)
    //  - Recording       -> finishes at bar boundary -> Playing
    //  - Playing         -> toggles Overdubbing (if `overdub=true`) or Stopped
    //  - Overdubbing     -> finishes overdub -> Playing
    void triggerLaneRecord (int laneIndex);
    void triggerLanePlayToggle (int laneIndex);
    void clearLane (int laneIndex);
    void clearAll();

    // Audio thread: advance all 4 lanes locked to `masterSamplePos` and
    // `samplesPerBar`. Reads live capture from `captureInput` (when a lane is
    // Recording or Overdubbing) and sums active non-muted lanes into `mixOut`.
    void processBlock (const juce::AudioBuffer<float>& captureInput,
                       juce::AudioBuffer<float>& mixOut,
                       int numSamples,
                       int64_t masterSamplePos,
                       int samplesPerBar);

    LaneStatus getLaneStatus (int laneIndex) const;

    // Message-thread bounce: renders all non-empty, non-muted lanes tiled to
    // the longest active lane length into `outBuffer` (stereo). Returns true
    // if at least one lane contributed audio.
    bool bounceMixTo (juce::AudioBuffer<float>& outBuffer) const;

    // Message-thread per-lane bounce: copies that lane's recorded stereo
    // audio (exactly its loop length, at its current gain) into `dest`.
    // Returns false if the lane index is invalid or the lane is empty
    // (no recorded audio). Unlike bounceMixTo(), a muted lane still copies:
    // an explicit per-lane bounce/stem export is a deliberate solo action.
    bool copyLaneAudioTo (int laneIndex, juce::AudioBuffer<float>& dest) const;

private:
    enum class PendingCmd : int
    {
        None       = 0,
        ArmRec     = 1,
        TogglePlay = 2,
        ToggleDub  = 3,
        Clear      = 4
    };

    struct Lane
    {
        juce::AudioBuffer<float> buffer;
        int maxSamples = 0;

        // Audio-thread owned playback/capture state.
        LaneState state         = LaneState::Empty;
        int       lengthSamples = 0;
        int       writePos      = 0;
        float     currentMuteGain = 1.0f;
        bool      queuedStop    = false;
        bool      queuedPlay    = false;
        bool      queuedDub     = false;

        // Cross-thread atomics.
        std::atomic<int>   lengthBars { 4 };
        std::atomic<float> gainDb     { 0.0f };
        std::atomic<bool>  muted      { false };
        std::atomic<int>   pendingCmd { static_cast<int> (PendingCmd::None) };

        // Status mirrors for UI polling.
        std::atomic<int>   reportedState        { static_cast<int> (LaneState::Empty) };
        std::atomic<int>   reportedLengthSamples { 0 };
        std::atomic<bool>  reportedQueued       { false };
        std::atomic<float> reportedLevel        { 0.0f };
    };

    void handleBarBoundary (Lane& lane, int samplesPerBar);

    std::array<Lane, maxLanes> lanes;
    double currentSampleRate = 44100.0;
};
