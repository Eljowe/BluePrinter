#pragma once

#include <JuceHeader.h>
#include <cstdint>

// Pure audio-buffer steps of the parallel chain routing in processBlock:
// building each chain's input scratch from its selected channels, adapting
// per-slot plugin bus widths (mono, stereo, sidechain, multi-out), and
// summing a chain's output back into the monitor mix / record bus at a
// configurable output channel offset. Kept free of processor state so it can
// be unit-tested without a plugin host (Tests/test_ChainRouting.cpp).
namespace ChainRouting
{
    static constexpr int maxBusChannels = 32;

    // Clears dest, then copies the selected channels the layout actually
    // has (mask bit n = channel n, ch < numChannels) **compacted** onto
    // dest's first channels, in ascending order. Compacting (rather than
    // preserving positions) lets any input feed a chain: a mono/stereo
    // plugin only reads its first channels, so a mic on input 4 would be
    // invisible if it were left on scratch channel 4. Channels the chain
    // didn't select — or that the layout doesn't have — stay silent.
    //
    // When `centerMono` is true and exactly one channel was copied into a
    // stereo-or-wider destination, channel 0 is duplicated onto channel 1 so
    // a mono guitar/mic feeds stereo FX centered rather than hard-left.
    inline void copyInputChannels (juce::AudioBuffer<float>& dest,
                                   const juce::AudioBuffer<float>& source,
                                   uint32_t mask,
                                   int numChannels,
                                   int numSamples,
                                   bool centerMono = false)
    {
        dest.clear();
        const int destChannels   = dest.getNumChannels();
        const int sourceChannels = juce::jmin (juce::jmin (numChannels, source.getNumChannels()),
                                               maxBusChannels);
        int out = 0;
        for (int ch = 0; ch < sourceChannels && out < destChannels; ++ch)
            if ((mask & (uint32_t (1) << ch)) != 0)
                dest.copyFrom (out++, 0, source, ch, 0, numSamples);

        if (centerMono && out == 1 && destChannels >= 2)
            dest.copyFrom (1, 0, dest, 0, 0, numSamples);
    }

    // Prepares a plugin slot's private scratch buffer (`slotBuf`) from the
    // chain's running buffer (`chainBuf`) before calling plugin->processBlock.
    // Guarantees:
    //  - Extra/auxiliary input channels (e.g. sidechain ch 2..3) are always
    //    cleared to silence so plugins never read stale data.
    //  - 0-input synths receive a silent buffer (no audio bleed).
    //  - Mono-input plugins (1 in) inside a stereo chain receive a mono sum
    //    (L + R) * 0.5 instead of dropping the right channel.
    //  - Stereo+ plugins on a mono chain receive duplicated mono on ch 0 & 1.
    inline void prepareSlotInput (juce::AudioBuffer<float>& slotBuf,
                                  const juce::AudioBuffer<float>& chainBuf,
                                  int pluginInputChannels,
                                  int numSamples)
    {
        const int samples = juce::jmin (numSamples,
                                        juce::jmin (slotBuf.getNumSamples(), chainBuf.getNumSamples()));
        slotBuf.clear (0, samples);

        if (pluginInputChannels <= 0 || chainBuf.getNumChannels() <= 0 || slotBuf.getNumChannels() <= 0)
            return;

        if (pluginInputChannels == 1 && chainBuf.getNumChannels() >= 2)
        {
            slotBuf.addFrom (0, 0, chainBuf, 0, 0, samples, 0.5f);
            slotBuf.addFrom (0, 0, chainBuf, 1, 0, samples, 0.5f);
            return;
        }

        const int toCopy = juce::jmin (pluginInputChannels,
                                       juce::jmin (chainBuf.getNumChannels(), slotBuf.getNumChannels()));
        for (int ch = 0; ch < toCopy; ++ch)
            slotBuf.copyFrom (ch, 0, chainBuf, ch, 0, samples);

        if (chainBuf.getNumChannels() == 1 && pluginInputChannels >= 2 && slotBuf.getNumChannels() >= 2)
            slotBuf.copyFrom (1, 0, chainBuf, 0, 0, samples);
    }

    // Copies a plugin slot's processed output (`slotBuf`) back into the
    // chain's running buffer (`chainBuf`).
    //  - 0-output plugins (MIDI FX / analyzers) leave `chainBuf` untouched.
    //  - Mono-output plugins (1 out) inside a stereo chain duplicate ch 0 to
    //    both ch 0 and ch 1 so the chain stays centered instead of leaking
    //    unprocessed dry audio on ch 1.
    //  - Stereo/multi-output plugins copy their main channels up to the
    //    chain buffer width (discarding unused aux multi-outs safely).
    inline void commitSlotOutput (juce::AudioBuffer<float>& chainBuf,
                                  const juce::AudioBuffer<float>& slotBuf,
                                  int pluginOutputChannels,
                                  int numSamples)
    {
        if (pluginOutputChannels <= 0 || chainBuf.getNumChannels() <= 0 || slotBuf.getNumChannels() <= 0)
            return;

        const int samples = juce::jmin (numSamples,
                                        juce::jmin (chainBuf.getNumSamples(), slotBuf.getNumSamples()));

        if (pluginOutputChannels == 1 && chainBuf.getNumChannels() >= 2)
        {
            chainBuf.copyFrom (0, 0, slotBuf, 0, 0, samples);
            chainBuf.copyFrom (1, 0, slotBuf, 0, 0, samples);
            return;
        }

        const int toCopy = juce::jmin (pluginOutputChannels,
                                       juce::jmin (chainBuf.getNumChannels(), slotBuf.getNumChannels()));
        for (int ch = 0; ch < toCopy; ++ch)
            chainBuf.copyFrom (ch, 0, slotBuf, ch, 0, samples);
    }

    // Adds source into dest (scaled by gain) across the channels the two
    // buffers share and that actually exist in this block (ch < numChannels).
    // Used for the capture bus and offset-0 summing.
    inline void sumInto (juce::AudioBuffer<float>& dest,
                         const juce::AudioBuffer<float>& source,
                         float gain,
                         int numSamples,
                         int numChannels)
    {
        const int channels = juce::jmin (
            juce::jmin (dest.getNumChannels(), source.getNumChannels()), numChannels);
        for (int ch = 0; ch < channels; ++ch)
            dest.addFrom (ch, 0, source, ch, 0, numSamples, gain);
    }

    // Adds up to `maxSourceChannels` from `source` into `dest` starting at
    // `destOffset` (e.g. offset 2 routes stereo ch 0..1 to hardware Outputs 3-4).
    // If `destOffset` is out of range for the current device (e.g. user moved
    // from an 8-out interface to 2-out laptop speakers), safely falls back to
    // offset 0 so the chain is never silently lost.
    inline void sumIntoAtOffset (juce::AudioBuffer<float>& dest,
                                 const juce::AudioBuffer<float>& source,
                                 float gain,
                                 int numSamples,
                                 int destOffset,
                                 int maxSourceChannels)
    {
        const int destChannels = dest.getNumChannels();
        if (destChannels <= 0 || source.getNumChannels() <= 0)
            return;

        const int effectiveOffset = (destOffset >= 0 && destOffset < destChannels) ? destOffset : 0;
        const int availableDest   = destChannels - effectiveOffset;
        const int channels        = juce::jmin (juce::jmin (source.getNumChannels(), maxSourceChannels),
                                                availableDest);
        for (int ch = 0; ch < channels; ++ch)
            dest.addFrom (effectiveOffset + ch, 0, source, ch, 0, numSamples, gain);
    }
}
