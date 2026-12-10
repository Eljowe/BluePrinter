#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <cstdint>

// Fixed-length capture for one song section (0068). It shares the processor's
// recordBuffer and record lock with the take recorder and the looper, but owns
// its own state so a song capture never rewrites the looper's loop descriptor.
//
// Message thread: arm/cancel/stop. Audio thread: captureBlock(). When the
// target is reached the module stops itself and leaves an auto-stop pending
// for the message thread to finalise (copy, peaks, WAV, document). No
// allocations and no blocking on the audio thread.
class SongCapture
{
public:
    bool isPreRollActive()  const { return preRollActive.load (std::memory_order_acquire); }
    bool isCaptureArmed()   const { return captureArmed.load (std::memory_order_acquire); }
    bool isRecording()      const { return recording.load (std::memory_order_acquire); }
    bool isActive()         const { return isPreRollActive() || isCaptureArmed(); }

    int64_t getWritePos()   const { return writePos.load (std::memory_order_acquire); }
    int64_t getTarget()     const { return targetSamples.load (std::memory_order_acquire); }
    int     getCountInBeats() const { return countInBeats.load (std::memory_order_acquire); }

    // Count-in arming: capture starts when beginCapture() is called by the
    // processBlock pre-roll transition.
    void armCountIn (int64_t target, int beats)
    {
        cancel();
        targetSamples.store (juce::jmax (static_cast<int64_t> (0), target), std::memory_order_release);
        countInBeats.store (juce::jlimit (0, 8, beats), std::memory_order_release);
        preRollActive.store (true, std::memory_order_release);
    }

    // Capture without a count-in.
    void armNow (int64_t target, int sourceOffset)
    {
        cancel();
        targetSamples.store (juce::jmax (static_cast<int64_t> (0), target), std::memory_order_release);
        countInBeats.store (0, std::memory_order_release);
        sourceSkipRemaining.store (juce::jmax (0, sourceOffset), std::memory_order_release);
        captureArmed.store (true, std::memory_order_release);
        recording.store (true, std::memory_order_release);
    }

    void setSourceSkip (int64_t frames) { sourceSkipRemaining.store (juce::jmax (static_cast<int64_t> (0), frames), std::memory_order_release); }

    void beginCapture()
    {
        preRollActive.store (false, std::memory_order_release);
        writePos.store (0, std::memory_order_release);
        captureArmed.store (true, std::memory_order_release);
        recording.store (true, std::memory_order_release);
    }

    // Manual stop: keep the captured length for the finalise path.
    void stop()
    {
        preRollActive.store (false, std::memory_order_release);
        captureArmed.store (false, std::memory_order_release);
        recording.store (false, std::memory_order_release);
    }

    // Cancel everything; nothing is finalised.
    void cancel()
    {
        preRollActive.store (false, std::memory_order_release);
        captureArmed.store (false, std::memory_order_release);
        recording.store (false, std::memory_order_release);
        autoStopPending.store (false, std::memory_order_release);
        sourceSkipRemaining.store (0, std::memory_order_release);
        writePos.store (0, std::memory_order_release);
        targetSamples.store (0, std::memory_order_release);
        countInBeats.store (0, std::memory_order_release);
    }

    bool consumeAutoStop() { return autoStopPending.exchange (false, std::memory_order_acq_rel); }

    // Number of leading source frames still to skip (host latency). The caller
    // sets it at capture start and consumes it as blocks are written.
    int64_t getSourceSkipRemaining() const { return sourceSkipRemaining.load (std::memory_order_acquire); }
    void consumeSourceSkip (int64_t frames) { sourceSkipRemaining.fetch_sub (frames, std::memory_order_acq_rel); }

    // Audio thread. Copies `numSamples` frames of `source` (after
    // `sourceOffset`) into `buffer` at writePos, clamped to the target and the
    // buffer capacity. Clears the armed flag and flags auto-stop at the target.
    void captureBlock (juce::AudioBuffer<float>& buffer, int maxSamples,
                       const juce::AudioBuffer<float>& source, int numSamples,
                       int sourceOffset)
    {
        if (! captureArmed.load (std::memory_order_acquire))
            return;

        const int64_t pos = writePos.load (std::memory_order_acquire);
        const int64_t target = targetSamples.load (std::memory_order_acquire);
        if (target <= 0 || pos >= target)
        {
            captureArmed.store (false, std::memory_order_release);
            recording.store (false, std::memory_order_release);
            autoStopPending.store (true, std::memory_order_release);
            return;
        }

        int toCopy = static_cast<int> (juce::jmin (
            static_cast<int64_t> (numSamples), target - pos,
            static_cast<int64_t> (maxSamples) - pos));
        toCopy = juce::jmax (0, toCopy);
        if (toCopy <= 0)
            return;

        const int channels = juce::jmin (buffer.getNumChannels(), source.getNumChannels());
        for (int ch = 0; ch < channels; ++ch)
            buffer.copyFrom (ch, static_cast<int> (pos), source, ch,
                             juce::jmax (0, sourceOffset), toCopy);

        const int64_t next = pos + toCopy;
        writePos.store (next, std::memory_order_release);

        if (next >= target)
        {
            captureArmed.store (false, std::memory_order_release);
            recording.store (false, std::memory_order_release);
            autoStopPending.store (true, std::memory_order_release);
        }
    }

private:
    std::atomic<bool>    preRollActive      { false };
    std::atomic<bool>    captureArmed       { false };
    std::atomic<bool>    recording           { false };
    std::atomic<bool>    autoStopPending    { false };
    std::atomic<int64_t> writePos            { 0 };
    std::atomic<int64_t> targetSamples       { 0 };
    std::atomic<int64_t> sourceSkipRemaining { 0 };
    std::atomic<int>     countInBeats        { 0 };
};