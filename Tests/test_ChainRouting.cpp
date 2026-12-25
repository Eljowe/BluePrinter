#include "TestRunner.h"
#include "ChainRouting.h"

namespace
{
juce::AudioBuffer<float> makeBuffer (int channels, int samples, float base)
{
    juce::AudioBuffer<float> buffer (channels, samples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < samples; ++i)
            buffer.setSample (ch, i, base + static_cast<float> (ch));
    return buffer;
}
}

BP_TEST (ChainRouting_copiesSelectedChannelsOnly)
{
    auto source = makeBuffer (2, 4, 1.0f);   // ch0 = 1, ch1 = 2
    auto dest = makeBuffer (2, 4, 9.0f);     // must be overwritten/cleared

    ChainRouting::copyInputChannels (dest, source, 0b01u, 2, 4);
    BP_CHECK_NEAR (dest.getSample (0, 0), 1.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 0.0f, 0.0001f);   // not selected -> silence

    ChainRouting::copyInputChannels (dest, source, 0b11u, 2, 4);
    BP_CHECK_NEAR (dest.getSample (0, 0), 1.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 2.0f, 0.0001f);
}

BP_TEST (ChainRouting_centersSingleSelectedInputWhenRequested)
{
    auto source = makeBuffer (4, 4, 1.0f);   // ch0=1, ch1=2, ch2=3, ch3=4
    auto dest = makeBuffer (2, 4, 9.0f);

    // Single mono channel (ch 3 = 4.0) duplicates to L and R when centerMono=true.
    ChainRouting::copyInputChannels (dest, source, uint32_t (1) << 3, 4, 4, true);
    BP_CHECK_NEAR (dest.getSample (0, 0), 4.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 4.0f, 0.0001f);

    // Two channels (ch 2 & 3) stay true stereo (L=3, R=4).
    ChainRouting::copyInputChannels (dest, source, (uint32_t (1) << 2) | (uint32_t (1) << 3), 4, 4, true);
    BP_CHECK_NEAR (dest.getSample (0, 0), 3.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 4.0f, 0.0001f);

    // Zero channels stays silent.
    ChainRouting::copyInputChannels (dest, source, 0u, 4, 4, true);
    BP_CHECK_NEAR (dest.getSample (0, 0), 0.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 0.0f, 0.0001f);
}

BP_TEST (ChainRouting_supportsUpTo32InputChannels)
{
    auto source = makeBuffer (32, 4, 1.0f);  // ch31 = 32.0
    auto dest = makeBuffer (2, 4, 0.0f);

    ChainRouting::copyInputChannels (dest, source, uint32_t (1) << 31, 32, 4, true);
    BP_CHECK_NEAR (dest.getSample (0, 0), 32.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 32.0f, 0.0001f);
}

BP_TEST (ChainRouting_silencesChannelsTheBlockLacks)
{
    auto source = makeBuffer (2, 4, 1.0f);
    auto dest = makeBuffer (2, 4, 9.0f);

    // Both channels selected but the block is mono (numChannels = 1): only
    // ch0 is copied, ch1 stays silent when centerMono=false.
    ChainRouting::copyInputChannels (dest, source, 0b11u, 1, 4);
    BP_CHECK_NEAR (dest.getSample (0, 0), 1.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 0.0f, 0.0001f);
}

BP_TEST (ChainRouting_compactsSelectedChannels)
{
    auto source = makeBuffer (4, 4, 1.0f);   // ch0=1, ch1=2, ch2=3, ch3=4
    auto dest = makeBuffer (4, 4, 9.0f);

    // Only channel 4 (index 3) selected: it lands on the chain's ch0 so a
    // mono/stereo plugin can read it.
    ChainRouting::copyInputChannels (dest, source, uint32_t (1) << 3, 4, 4);
    BP_CHECK_NEAR (dest.getSample (0, 0), 4.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 0.0f, 0.0001f);

    // Channels 3 and 4 (indices 2,3) compact to ch0/ch1.
    ChainRouting::copyInputChannels (dest, source, (uint32_t (1) << 2) | (uint32_t (1) << 3), 4, 4);
    BP_CHECK_NEAR (dest.getSample (0, 0), 3.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 4.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (2, 0), 0.0f, 0.0001f);
}

BP_TEST (ChainRouting_adaptsMonoPluginInsideStereoChain)
{
    auto chainBuf = makeBuffer (2, 4, 2.0f); // L=2, R=3
    auto slotBuf  = makeBuffer (2, 4, 9.0f);

    // Mono-in plugin receives (L + R) * 0.5 = 2.5 on ch0, ch1 cleared.
    ChainRouting::prepareSlotInput (slotBuf, chainBuf, 1, 4);
    BP_CHECK_NEAR (slotBuf.getSample (0, 0), 2.5f, 0.0001f);
    BP_CHECK_NEAR (slotBuf.getSample (1, 0), 0.0f, 0.0001f);

    // Simulate mono plugin processing ch0 -> 7.0 while leaving ch1 untouched.
    for (int i = 0; i < 4; ++i)
        slotBuf.setSample (0, i, 7.0f);

    // Mono-out plugin duplicates ch0 to both L and R of chainBuf (no dry leak on R).
    ChainRouting::commitSlotOutput (chainBuf, slotBuf, 1, 4);
    BP_CHECK_NEAR (chainBuf.getSample (0, 0), 7.0f, 0.0001f);
    BP_CHECK_NEAR (chainBuf.getSample (1, 0), 7.0f, 0.0001f);
}

BP_TEST (ChainRouting_adaptsSidechainAndMultiOutPluginsSafely)
{
    auto chainBuf = makeBuffer (2, 4, 1.0f);  // L=1, R=2
    auto slotBuf  = makeBuffer (16, 4, 9.0f); // 4-in sidechain or 16-out synth

    // 4-in sidechain plugin: main L/R copied, sidechain ch 2..3 cleared.
    ChainRouting::prepareSlotInput (slotBuf, chainBuf, 4, 4);
    BP_CHECK_NEAR (slotBuf.getSample (0, 0), 1.0f, 0.0001f);
    BP_CHECK_NEAR (slotBuf.getSample (1, 0), 2.0f, 0.0001f);
    BP_CHECK_NEAR (slotBuf.getSample (2, 0), 0.0f, 0.0001f);
    BP_CHECK_NEAR (slotBuf.getSample (3, 0), 0.0f, 0.0001f);

    // 0-in / 16-out synth: all inputs cleared, main stereo outs committed.
    ChainRouting::prepareSlotInput (slotBuf, chainBuf, 0, 4);
    BP_CHECK_NEAR (slotBuf.getSample (0, 0), 0.0f, 0.0001f);
    for (int i = 0; i < 4; ++i)
    {
        slotBuf.setSample (0, i, 0.4f);
        slotBuf.setSample (1, i, 0.6f);
        slotBuf.setSample (15, i, 0.9f);
    }
    ChainRouting::commitSlotOutput (chainBuf, slotBuf, 16, 4);
    BP_CHECK_NEAR (chainBuf.getSample (0, 0), 0.4f, 0.0001f);
    BP_CHECK_NEAR (chainBuf.getSample (1, 0), 0.6f, 0.0001f);
}

BP_TEST (ChainRouting_zeroOutputPluginPreservesChainAudio)
{
    auto chainBuf = makeBuffer (2, 4, 3.0f);
    auto slotBuf  = makeBuffer (2, 4, 0.0f);

    ChainRouting::commitSlotOutput (chainBuf, slotBuf, 0, 4);
    BP_CHECK_NEAR (chainBuf.getSample (0, 0), 3.0f, 0.0001f);
    BP_CHECK_NEAR (chainBuf.getSample (1, 0), 4.0f, 0.0001f);
}

BP_TEST (ChainRouting_sumsWithGainAcrossSharedChannels)
{
    auto dest = makeBuffer (2, 4, 1.0f);
    auto source = makeBuffer (2, 4, 2.0f);   // ch0 = 2, ch1 = 3

    ChainRouting::sumInto (dest, source, 0.5f, 4, 2);
    BP_CHECK_NEAR (dest.getSample (0, 0), 1.0f + 1.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 2.0f + 1.5f, 0.0001f);

    // Gain 0 leaves the mix untouched.
    auto two = makeBuffer (2, 4, 5.0f);
    ChainRouting::sumInto (two, source, 0.0f, 4, 2);
    BP_CHECK_NEAR (two.getSample (0, 0), 5.0f, 0.0001f);
}

BP_TEST (ChainRouting_sumsOnlySharedChannels)
{
    auto dest = makeBuffer (1, 4, 0.0f);
    auto source = makeBuffer (2, 4, 2.0f);

    ChainRouting::sumInto (dest, source, 1.0f, 4, 2);
    BP_CHECK_NEAR (dest.getSample (0, 0), 2.0f, 0.0001f);
}

BP_TEST (ChainRouting_sumClampsToTheBlockChannels)
{
    auto dest = makeBuffer (2, 4, 0.0f);
    auto source = makeBuffer (2, 4, 3.0f);

    // Mono block: only ch0 is summed even though both buffers have two.
    ChainRouting::sumInto (dest, source, 1.0f, 4, 1);
    BP_CHECK_NEAR (dest.getSample (0, 0), 3.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 1.0f, 0.0001f);   // untouched
}

BP_TEST (ChainRouting_sumsIntoOutputChannelOffsetWithFallback)
{
    juce::AudioBuffer<float> dest (4, 4);
    dest.clear();
    auto source = makeBuffer (2, 4, 2.0f);   // ch0=2, ch1=3

    // Route stereo source to Outputs 3-4 (offset 2).
    ChainRouting::sumIntoAtOffset (dest, source, 1.0f, 4, 2, 2);
    BP_CHECK_NEAR (dest.getSample (0, 0), 0.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (1, 0), 0.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (2, 0), 2.0f, 0.0001f);
    BP_CHECK_NEAR (dest.getSample (3, 0), 3.0f, 0.0001f);

    // If hardware shrinks to 2 outputs, offset 2 falls back safely to offset 0.
    juce::AudioBuffer<float> stereoDest (2, 4);
    stereoDest.clear();
    ChainRouting::sumIntoAtOffset (stereoDest, source, 1.0f, 4, 2, 2);
    BP_CHECK_NEAR (stereoDest.getSample (0, 0), 2.0f, 0.0001f);
    BP_CHECK_NEAR (stereoDest.getSample (1, 0), 3.0f, 0.0001f);
}
