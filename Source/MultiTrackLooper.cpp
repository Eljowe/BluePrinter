#include "MultiTrackLooper.h"

#include <cmath>

namespace
{
int clampBars (int bars)
{
    if (bars <= 1) return 1;
    if (bars <= 2) return 2;
    if (bars <= 4) return 4;
    if (bars <= 8) return 8;
    return 16;
}
} // namespace

MultiTrackLooper::MultiTrackLooper() = default;

void MultiTrackLooper::prepare (double sampleRate, int maxSecondsPerLane)
{
    currentSampleRate = (sampleRate > 0.0) ? sampleRate : 44100.0;
    const int maxSamples = juce::jmax (1, static_cast<int> (currentSampleRate * juce::jmax (4, maxSecondsPerLane)));

    for (auto& lane : lanes)
    {
        lane.buffer.setSize (2, maxSamples, false, true, false);
        lane.buffer.clear();
        lane.maxSamples = maxSamples;
        lane.state = LaneState::Empty;
        lane.lengthSamples = 0;
        lane.writePos = 0;
        lane.currentMuteGain = lane.muted.load (std::memory_order_acquire) ? 0.0f : 1.0f;
        lane.queuedStop = false;
        lane.queuedPlay = false;
        lane.queuedDub = false;
        lane.pendingCmd.store (static_cast<int> (PendingCmd::None), std::memory_order_release);
        lane.reportedState.store (static_cast<int> (LaneState::Empty), std::memory_order_release);
        lane.reportedLengthSamples.store (0, std::memory_order_release);
        lane.reportedQueued.store (false, std::memory_order_release);
        lane.reportedLevel.store (0.0f, std::memory_order_release);
    }
}

void MultiTrackLooper::release()
{
    for (auto& lane : lanes)
    {
        lane.buffer.setSize (0, 0);
        lane.maxSamples = 0;
        lane.state = LaneState::Empty;
        lane.lengthSamples = 0;
        lane.writePos = 0;
        lane.reportedState.store (static_cast<int> (LaneState::Empty), std::memory_order_release);
        lane.reportedLengthSamples.store (0, std::memory_order_release);
    }
}

void MultiTrackLooper::setLaneLengthBars (int laneIndex, int bars)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    lanes[static_cast<size_t> (laneIndex)].lengthBars.store (clampBars (bars), std::memory_order_release);
}

void MultiTrackLooper::setLaneGainDb (int laneIndex, float db)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    lanes[static_cast<size_t> (laneIndex)].gainDb.store (juce::jlimit (-60.0f, 6.0f, db), std::memory_order_release);
}

void MultiTrackLooper::setLaneMuted (int laneIndex, bool muted)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    lanes[static_cast<size_t> (laneIndex)].muted.store (muted, std::memory_order_release);
}

void MultiTrackLooper::triggerLaneRecord (int laneIndex)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    auto& lane = lanes[static_cast<size_t> (laneIndex)];
    const auto st = static_cast<LaneState> (lane.reportedState.load (std::memory_order_acquire));
    if (st == LaneState::Playing || st == LaneState::Overdubbing)
        lane.pendingCmd.store (static_cast<int> (PendingCmd::ToggleDub), std::memory_order_release);
    else
        lane.pendingCmd.store (static_cast<int> (PendingCmd::ArmRec), std::memory_order_release);
}

void MultiTrackLooper::triggerLanePlayToggle (int laneIndex)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    lanes[static_cast<size_t> (laneIndex)].pendingCmd.store (
        static_cast<int> (PendingCmd::TogglePlay), std::memory_order_release);
}

void MultiTrackLooper::clearLane (int laneIndex)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    lanes[static_cast<size_t> (laneIndex)].pendingCmd.store (
        static_cast<int> (PendingCmd::Clear), std::memory_order_release);
}

void MultiTrackLooper::clearAll()
{
    for (int i = 0; i < maxLanes; ++i)
        clearLane (i);
}

void MultiTrackLooper::handleBarBoundary (Lane& lane, int samplesPerBar)
{
    if (lane.state == LaneState::ArmedRec)
    {
        const int targetBars = clampBars (lane.lengthBars.load (std::memory_order_acquire));
        const int targetSamples = juce::jlimit (1, lane.maxSamples, targetBars * samplesPerBar);
        lane.lengthSamples = targetSamples;
        lane.writePos = 0;
        lane.buffer.clear (0, targetSamples);
        lane.state = LaneState::Recording;
        lane.queuedPlay = false;
        lane.queuedStop = false;
        lane.queuedDub = false;
        return;
    }

    if (lane.queuedStop && (lane.state == LaneState::Playing || lane.state == LaneState::Overdubbing))
    {
        lane.state = LaneState::Stopped;
        lane.queuedStop = false;
        lane.queuedDub = false;
        return;
    }

    if (lane.queuedPlay && lane.state == LaneState::Stopped && lane.lengthSamples > 0)
    {
        lane.state = LaneState::Playing;
        lane.queuedPlay = false;
        return;
    }

    if (lane.queuedDub)
    {
        lane.queuedDub = false;
        if (lane.state == LaneState::Playing && lane.lengthSamples > 0)
            lane.state = LaneState::Overdubbing;
        else if (lane.state == LaneState::Overdubbing)
            lane.state = LaneState::Playing;
    }
}

void MultiTrackLooper::processBlock (const juce::AudioBuffer<float>& captureInput,
                                     juce::AudioBuffer<float>& mixOut,
                                     int numSamples,
                                     int64_t masterSamplePos,
                                     int samplesPerBar)
{
    if (numSamples <= 0 || samplesPerBar <= 0)
        return;

    const int inCh  = captureInput.getNumChannels();
    const int outCh = mixOut.getNumChannels();
    const int rampSamples = juce::jmax (1, static_cast<int> (currentSampleRate * 0.005));
    const float rampStep = 1.0f / static_cast<float> (rampSamples);

    for (auto& lane : lanes)
    {
        if (lane.maxSamples <= 0)
            continue;

        // 1. Consume pending message-thread command (lock-free).
        const auto cmd = static_cast<PendingCmd> (
            lane.pendingCmd.exchange (static_cast<int> (PendingCmd::None), std::memory_order_acq_rel));

        if (cmd == PendingCmd::Clear)
        {
            lane.state = LaneState::Empty;
            lane.lengthSamples = 0;
            lane.writePos = 0;
            lane.queuedStop = false;
            lane.queuedPlay = false;
            lane.queuedDub = false;
        }
        else if (cmd == PendingCmd::ArmRec)
        {
            if (lane.state == LaneState::Empty || lane.state == LaneState::Stopped)
                lane.state = LaneState::ArmedRec;
            else if (lane.state == LaneState::ArmedRec)
                lane.state = (lane.lengthSamples > 0) ? LaneState::Stopped : LaneState::Empty;
        }
        else if (cmd == PendingCmd::TogglePlay)
        {
            if (lane.state == LaneState::Playing || lane.state == LaneState::Overdubbing)
                lane.queuedStop = ! lane.queuedStop;
            else if (lane.state == LaneState::Stopped && lane.lengthSamples > 0)
                lane.queuedPlay = ! lane.queuedPlay;
        }
        else if (cmd == PendingCmd::ToggleDub)
        {
            if (lane.state == LaneState::Playing || lane.state == LaneState::Overdubbing)
                lane.queuedDub = ! lane.queuedDub;
        }

        // 2. Process sample-by-sample across any bar boundary inside this block.
        const float laneGain = juce::Decibels::decibelsToGain (lane.gainDb.load (std::memory_order_acquire));
        const float targetMute = lane.muted.load (std::memory_order_acquire) ? 0.0f : 1.0f;
        float peak = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            const int64_t pos = masterSamplePos + i;
            if ((pos % samplesPerBar) == 0)
                handleBarBoundary (lane, samplesPerBar);

            // Smooth click-free mute ramp (~5 ms).
            if (lane.currentMuteGain < targetMute)
                lane.currentMuteGain = juce::jmin (targetMute, lane.currentMuteGain + rampStep);
            else if (lane.currentMuteGain > targetMute)
                lane.currentMuteGain = juce::jmax (targetMute, lane.currentMuteGain - rampStep);

            if (lane.state == LaneState::Recording && lane.lengthSamples > 0)
            {
                const float inL = (inCh > 0) ? captureInput.getSample (0, i) : 0.0f;
                const float inR = (inCh > 1) ? captureInput.getSample (1, i) : inL;
                lane.buffer.setSample (0, lane.writePos, inL);
                lane.buffer.setSample (1, lane.writePos, inR);
                ++lane.writePos;
                if (lane.writePos >= lane.lengthSamples)
                {
                    lane.writePos = 0;
                    lane.state = LaneState::Playing;
                }
            }
            else if ((lane.state == LaneState::Playing || lane.state == LaneState::Overdubbing)
                     && lane.lengthSamples > 0)
            {
                const int readIdx = static_cast<int> (pos % lane.lengthSamples);
                const float l = lane.buffer.getSample (0, readIdx);
                const float r = lane.buffer.getSample (1, readIdx);

                if (lane.state == LaneState::Overdubbing)
                {
                    const float inL = (inCh > 0) ? captureInput.getSample (0, i) : 0.0f;
                    const float inR = (inCh > 1) ? captureInput.getSample (1, i) : inL;
                    lane.buffer.setSample (0, readIdx, l + inL);
                    lane.buffer.setSample (1, readIdx, r + inR);
                }

                const float g = laneGain * lane.currentMuteGain;
                if (g > 0.0f)
                {
                    const float outL = l * g;
                    const float outR = r * g;
                    if (outCh > 0) mixOut.addSample (0, i, outL);
                    if (outCh > 1) mixOut.addSample (1, i, outR);
                    peak = juce::jmax (peak, juce::jmax (std::abs (outL), std::abs (outR)));
                }
            }
        }

        // 3. Publish status mirrors for UI.
        lane.reportedState.store (static_cast<int> (lane.state), std::memory_order_release);
        lane.reportedLengthSamples.store (lane.lengthSamples, std::memory_order_release);
        lane.reportedQueued.store (lane.state == LaneState::ArmedRec || lane.queuedStop
                                   || lane.queuedPlay || lane.queuedDub,
                                   std::memory_order_release);
        lane.reportedLevel.store (peak, std::memory_order_release);
    }
}

MultiTrackLooper::LaneStatus MultiTrackLooper::getLaneStatus (int laneIndex) const
{
    LaneStatus st;
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return st;
    const auto& lane = lanes[static_cast<size_t> (laneIndex)];
    st.state         = static_cast<LaneState> (lane.reportedState.load (std::memory_order_acquire));
    st.lengthBars    = lane.lengthBars.load (std::memory_order_acquire);
    st.lengthSamples = lane.reportedLengthSamples.load (std::memory_order_acquire);
    st.muted         = lane.muted.load (std::memory_order_acquire);
    st.queuedAction  = lane.reportedQueued.load (std::memory_order_acquire);
    st.gainDb        = lane.gainDb.load (std::memory_order_acquire);
    st.level         = lane.reportedLevel.load (std::memory_order_acquire);
    return st;
}

bool MultiTrackLooper::bounceMixTo (juce::AudioBuffer<float>& outBuffer) const
{
    int maxLen = 0;
    for (const auto& lane : lanes)
    {
        const auto st = static_cast<LaneState> (lane.reportedState.load (std::memory_order_acquire));
        const int len = lane.reportedLengthSamples.load (std::memory_order_acquire);
        if (len > 0 && ! lane.muted.load (std::memory_order_acquire)
            && (st == LaneState::Playing || st == LaneState::Overdubbing || st == LaneState::Stopped))
        {
            maxLen = juce::jmax (maxLen, len);
        }
    }

    if (maxLen <= 0)
        return false;

    outBuffer.setSize (2, maxLen, false, true, false);
    outBuffer.clear();

    for (const auto& lane : lanes)
    {
        const auto st = static_cast<LaneState> (lane.reportedState.load (std::memory_order_acquire));
        const int len = lane.reportedLengthSamples.load (std::memory_order_acquire);
        if (len <= 0 || lane.muted.load (std::memory_order_acquire)
            || lane.buffer.getNumSamples() < len
            || (st != LaneState::Playing && st != LaneState::Overdubbing && st != LaneState::Stopped))
            continue;

        const float gain = juce::Decibels::decibelsToGain (lane.gainDb.load (std::memory_order_acquire));
        for (int pos = 0; pos < maxLen; pos += len)
        {
            const int chunk = juce::jmin (len, maxLen - pos);
            outBuffer.addFrom (0, pos, lane.buffer, 0, 0, chunk, gain);
            outBuffer.addFrom (1, pos, lane.buffer, 1, 0, chunk, gain);
        }
    }
    return true;
}

bool MultiTrackLooper::copyLaneAudioTo (int laneIndex, juce::AudioBuffer<float>& dest) const
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return false;

    const auto& lane = lanes[static_cast<size_t> (laneIndex)];
    const auto st = static_cast<LaneState> (lane.reportedState.load (std::memory_order_acquire));
    const int len = lane.reportedLengthSamples.load (std::memory_order_acquire);

    // Empty = never recorded (or cleared): no Playing/Overdubbing/Stopped
    // audio of positive length in the preallocated buffer.
    if (len <= 0 || lane.buffer.getNumSamples() < len
        || (st != LaneState::Playing && st != LaneState::Overdubbing && st != LaneState::Stopped))
        return false;

    dest.setSize (2, len, false, true, false);
    dest.clear();

    const float gain = juce::Decibels::decibelsToGain (lane.gainDb.load (std::memory_order_acquire));
    dest.addFrom (0, 0, lane.buffer, 0, 0, len, gain);
    if (lane.buffer.getNumChannels() > 1)
        dest.addFrom (1, 0, lane.buffer, 1, 0, len, gain);
    else
        dest.addFrom (1, 0, lane.buffer, 0, 0, len, gain);

    return true;
}
