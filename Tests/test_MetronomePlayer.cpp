#include "TestRunner.h"
#include "MetronomePlayer.h"

#include <cmath>

namespace
{
std::shared_ptr<const std::vector<float>> makeClickBuffer (int length, float value)
{
    return std::make_shared<const std::vector<float>> (static_cast<size_t> (length), value);
}

float sumAbs (const juce::AudioBuffer<float>& b)
{
    float s = 0.0f;
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = 0; i < b.getNumSamples(); ++i)
            s += std::abs (b.getSample (ch, i));
    return s;
}
}

BP_TEST (MetronomePlayer_rendersAndRingsOutClicks)
{
    MetronomePlayer player;
    player.setContext (48000.0, 120.0, 4); // beat = 24000 samples

    auto tick = makeClickBuffer (100, 1.0f);
    auto accent = makeClickBuffer (100, 1.0f);

    // Block 0..63: beat 0 lands at sample 0 (accent) and 64 of its 100
    // samples render here.
    juce::AudioBuffer<float> first (1, 64);
    first.clear();
    player.render (first, 0, 64, tick, accent);
    BP_CHECK_NEAR (first.getSample (0, 0), 1.0f, 0.001f);
    BP_CHECK_NEAR (sumAbs (first), 64.0f, 0.5f);

    // Block 64..127: the remaining 36-sample tail rings out.
    juce::AudioBuffer<float> second (1, 64);
    second.clear();
    player.render (second, 64, 64, tick, accent);
    BP_CHECK_NEAR (sumAbs (second), 36.0f, 0.5f);

    // Beat 1 (sample 24000) fires the softer tick.
    juce::AudioBuffer<float> beatBlock (1, 100);
    beatBlock.clear();
    player.render (beatBlock, 24000, 100, tick, accent);
    BP_CHECK_NEAR (beatBlock.getSample (0, 0), 1.0f, 0.001f);

    // A block with no beat and no ringing click stays silent.
    juce::AudioBuffer<float> quiet (1, 1000);
    quiet.clear();
    player.render (quiet, 1000, 1000, tick, accent);
    BP_CHECK_NEAR (sumAbs (quiet), 0.0f, 0.0001f);
}

BP_TEST (MetronomePlayer_resetAndBackwardJumpDropRingingClicks)
{
    MetronomePlayer player;
    player.setContext (48000.0, 120.0, 4);

    auto tick = makeClickBuffer (100, 1.0f);
    auto accent = makeClickBuffer (100, 1.0f);

    // Beat 1 at sample 24000; 64 of its 100 samples render, 36 ring.
    juce::AudioBuffer<float> first (1, 64);
    first.clear();
    player.render (first, 24000, 64, tick, accent);

    // A backward jump (start < last) is a clock reset: the tail must not
    // appear (there is no beat in 100..163 either).
    juce::AudioBuffer<float> jumped (1, 64);
    jumped.clear();
    player.render (jumped, 100, 64, tick, accent);
    BP_CHECK_NEAR (sumAbs (jumped), 0.0f, 0.0001f);

    // reset() also clears the ringing state.
    juce::AudioBuffer<float> a (1, 64);
    a.clear();
    player.render (a, 24000, 64, tick, accent);
    player.reset();

    juce::AudioBuffer<float> b (1, 64);
    b.clear();
    player.render (b, 24064, 64, tick, accent); // no beat in range
    BP_CHECK_NEAR (sumAbs (b), 0.0f, 0.0001f);
}

BP_TEST (MetronomePlayer_accentsFirstBeatOfAMeterBar)
{
    // 6/8 at 120 BPM @ 48 kHz: the beat is an eighth = 12000 samples and a bar
    // is 6 beats. Distinguish accent from tick by value.
    auto tick = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);

    auto renderBeat = [&] (juce::int64 pos)
    {
        MetronomePlayer p;
        p.setContext (48000.0, 120.0, 6, 8);
        juce::AudioBuffer<float> block (1, 10);
        block.clear();
        p.render (block, pos, 10, tick, accent);
        return block.getSample (0, 0);
    };

    BP_CHECK_NEAR (renderBeat (0),     2.0f, 0.001f);   // bar downbeat
    BP_CHECK_NEAR (renderBeat (12000), 1.0f, 0.001f);   // beat 2
    BP_CHECK_NEAR (renderBeat (72000), 2.0f, 0.001f);   // next bar downbeat
}

BP_TEST (MetronomePlayer_subdivisionsPlaceExtraClicks)
{
    // 120 BPM @ 48 kHz: a beat is 24000 samples; an eighth subdivision puts a
    // sub-click halfway, at 12000.
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);
    auto sub    = makeClickBuffer (10, 0.5f);

    MetronomePlayer p;
    p.setContext (48000.0, 120.0, 4, 4, 2, 0x0001);

    juce::AudioBuffer<float> block (1, 36000);
    block.clear();
    p.render (block, 0, 36000, tick, accent, sub);

    BP_CHECK_NEAR (block.getSample (0, 0),     2.0f, 0.001f);  // bar downbeat (accent)
    BP_CHECK_NEAR (block.getSample (0, 12000), 0.5f, 0.001f);  // eighth sub-click
    BP_CHECK_NEAR (block.getSample (0, 24000), 1.0f, 0.001f);  // beat 2 (tick)
}

BP_TEST (MetronomePlayer_subdivisionCatchesThePreviousBeatsSubClick)
{
    // A block that starts after beat 0 must still render that beat's sub-click
    // (grid walking, not the integer beat loop, finds it).
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);
    auto sub    = makeClickBuffer (10, 0.5f);

    MetronomePlayer p;
    p.setContext (48000.0, 120.0, 4, 4, 2, 0x0001);

    juce::AudioBuffer<float> block (1, 4000);
    block.clear();
    p.render (block, 10000, 4000, tick, accent, sub);

    // Sample 12000 (sub of beat 0), 2000 samples into the block.
    BP_CHECK_NEAR (block.getSample (0, 2000), 0.5f, 0.001f);
}

BP_TEST (MetronomePlayer_accentMaskSelectsTheBeats)
{
    // Mask 0b0011: beats 0 and 1 of the bar accent, beats 2 and 3 tick.
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);

    auto renderBeat = [&] (juce::int64 pos)
    {
        MetronomePlayer p;
        p.setContext (48000.0, 120.0, 4, 4, 0, 0x0003);
        juce::AudioBuffer<float> block (1, 10);
        block.clear();
        p.render (block, pos, 10, tick, accent);
        return block.getSample (0, 0);
    };

    BP_CHECK_NEAR (renderBeat (0),     2.0f, 0.001f);   // beat 0 accented
    BP_CHECK_NEAR (renderBeat (24000), 2.0f, 0.001f);   // beat 1 accented
    BP_CHECK_NEAR (renderBeat (48000), 1.0f, 0.001f);   // beat 2 tick
    BP_CHECK_NEAR (renderBeat (72000), 1.0f, 0.001f);   // beat 3 tick
    BP_CHECK_NEAR (renderBeat (96000), 2.0f, 0.001f);   // next bar beat 0
}

BP_TEST (MetronomePlayer_subdivisionClicksAreNeverAccented)
{
    // Even with every beat accented, the in-between sixteenth clicks use the
    // sub voice.
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);
    auto sub    = makeClickBuffer (10, 0.5f);

    // 120 BPM @ 48 kHz, quarter = 24000 samples, sixteenth = 6000.
    auto renderAt = [&] (juce::int64 pos)
    {
        MetronomePlayer p;
        p.setContext (48000.0, 120.0, 4, 4, 4, 0xFFFF);
        juce::AudioBuffer<float> block (1, 10);
        block.clear();
        p.render (block, pos, 10, tick, accent, sub);
        return block.getSample (0, 0);
    };

    BP_CHECK_NEAR (renderAt (0),     2.0f, 0.001f);   // beat (accented)
    BP_CHECK_NEAR (renderAt (6000),  0.5f, 0.001f);   // sixteenth sub-click
    BP_CHECK_NEAR (renderAt (12000), 0.5f, 0.001f);   // sub
    BP_CHECK_NEAR (renderAt (18000), 0.5f, 0.001f);   // sub
    BP_CHECK_NEAR (renderAt (24000), 2.0f, 0.001f);   // next beat (accented)
}

BP_TEST (MetronomePlayer_tripletSubdivisions)
{
    // 120 BPM @ 48 kHz: quarter = 24000 samples, a triplet sub-click is 8000.
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);
    auto sub    = makeClickBuffer (10, 0.5f);

    MetronomePlayer p;
    p.setContext (48000.0, 120.0, 4, 4, 3, 0x0001);

    juce::AudioBuffer<float> block (1, 24000);
    block.clear();
    p.render (block, 0, 24000, tick, accent, sub);

    BP_CHECK_NEAR (block.getSample (0, 0),     2.0f, 0.001f);  // beat (accent)
    BP_CHECK_NEAR (block.getSample (0, 8000),  0.5f, 0.001f);  // triplet sub
    BP_CHECK_NEAR (block.getSample (0, 16000), 0.5f, 0.001f);  // triplet sub
}

BP_TEST (MetronomePlayer_rhythmHelpersNormaliseAndFit)
{
    // Subdivisions: 2/3/4 valid, anything else is off.
    BP_CHECK_EQ (MetronomePlayer::normaliseSubdivision (0), 0);
    BP_CHECK_EQ (MetronomePlayer::normaliseSubdivision (2), 2);
    BP_CHECK_EQ (MetronomePlayer::normaliseSubdivision (3), 3);
    BP_CHECK_EQ (MetronomePlayer::normaliseSubdivision (4), 4);
    BP_CHECK_EQ (MetronomePlayer::normaliseSubdivision (5), 0);

    // Meter change: keep the accent bits that fit, clear the rest.
    BP_CHECK_EQ (MetronomePlayer::fitAccentMaskToBeats (0xFFFF, 4), 0x000F);
    BP_CHECK_EQ (MetronomePlayer::fitAccentMaskToBeats (0x0005, 3), 0x0005); // bits 0 + 2 survive
    BP_CHECK_EQ (MetronomePlayer::fitAccentMaskToBeats (0x0005, 1), 0x0001); // bit 2 dropped
    BP_CHECK_EQ (MetronomePlayer::fitAccentMaskToBeats (0x0000, 4), 0x0000); // all-off is allowed
}

BP_TEST (MetronomePlayer_clickOutputOffsetRoutesToStereoPair)
{
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);

    // Offset 2 (Out 3-4) on a 4-channel buffer: the downbeat accent lands
    // only on channels 2 and 3, leaving the main pair (0 and 1) silent.
    {
        MetronomePlayer player;
        player.setContext (48000.0, 120.0, 4);
        juce::AudioBuffer<float> block (4, 10);
        block.clear();
        player.render (block, 0, 10, tick, accent, nullptr, 2);
        BP_CHECK_NEAR (block.getSample (0, 0), 0.0f, 0.0001f);
        BP_CHECK_NEAR (block.getSample (1, 0), 0.0f, 0.0001f);
        BP_CHECK_NEAR (block.getSample (2, 0), 2.0f, 0.001f);
        BP_CHECK_NEAR (block.getSample (3, 0), 2.0f, 0.001f);
    }

    // Offset 2 on a 2-channel buffer is out of range (a saved cue pair on a
    // smaller device): fall back to the main pair so the click stays audible.
    {
        MetronomePlayer player;
        player.setContext (48000.0, 120.0, 4);
        juce::AudioBuffer<float> block (2, 10);
        block.clear();
        player.render (block, 0, 10, tick, accent, nullptr, 2);
        BP_CHECK_NEAR (block.getSample (0, 0), 2.0f, 0.001f);
        BP_CHECK_NEAR (block.getSample (1, 0), 2.0f, 0.001f);
    }
}

BP_TEST (MetronomePlayer_masterGainScalesAllVoicesWithoutChangingLiveMix)
{
    auto tick   = makeClickBuffer (10, 1.0f);
    auto accent = makeClickBuffer (10, 2.0f);
    auto sub    = makeClickBuffer (10, 0.5f);

    for (const float gain : { 0.0f, 0.25f, 1.0f })
    {
        MetronomePlayer player;
        player.setContext (48000.0, 120.0, 4, 4, 2, 0x0001, gain);
        juce::AudioBuffer<float> block (2, 36000);
        for (int ch = 0; ch < block.getNumChannels(); ++ch)
            juce::FloatVectorOperations::fill (block.getWritePointer (ch), 0.1f, block.getNumSamples());

        player.render (block, 0, block.getNumSamples(), tick, accent, sub);

        for (int ch = 0; ch < block.getNumChannels(); ++ch)
        {
            BP_CHECK_NEAR (block.getSample (ch, 0),     0.1f + 2.0f * gain, 0.0001f);
            BP_CHECK_NEAR (block.getSample (ch, 12000), 0.1f + 0.5f * gain, 0.0001f);
            BP_CHECK_NEAR (block.getSample (ch, 24000), 0.1f + 1.0f * gain, 0.0001f);
            BP_CHECK_NEAR (block.getSample (ch, 100),   0.1f, 0.0001f);
        }
    }
}

BP_TEST (MetronomePlayer_masterGainChangesAlsoApplyToRingingTails)
{
    auto click = makeClickBuffer (256, 1.0f);
    MetronomePlayer player;
    player.setContext (48000.0, 120.0, 4);
    juce::AudioBuffer<float> block (1, 64);
    block.clear();
    player.render (block, 0, 64, click, click);
    BP_CHECK_NEAR (sumAbs (block), 64.0f, 0.0001f);

    player.setContext (48000.0, 120.0, 4, 4, 0, 0x0001, 0.25f);
    block.clear();
    player.render (block, 64, 64, click, click);
    BP_CHECK_NEAR (sumAbs (block), 16.0f, 0.0001f);

    player.setContext (48000.0, 120.0, 4, 4, 0, 0x0001, 0.0f);
    block.clear();
    player.render (block, 128, 64, click, click);
    BP_CHECK_NEAR (sumAbs (block), 0.0f, 0.0001f);

    player.setContext (48000.0, 120.0, 4);
    block.clear();
    player.render (block, 192, 64, click, click);
    BP_CHECK_NEAR (sumAbs (block), 64.0f, 0.0001f);
}
