#include "TestRunner.h"
#include "MeterMath.h"

#include <limits>

BP_TEST (MeterMath_measuresPeakAndRms)
{
    juce::AudioBuffer<float> buf (2, 8);
    buf.clear();
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 8; ++i)
            buf.setSample (ch, i, 0.5f);

    auto m = MeterMath::measure (buf, 8, 1.0f);
    BP_CHECK_NEAR (m.peak, 0.5f, 0.0001f);
    BP_CHECK_NEAR (m.rms, 0.5f, 0.0001f);

    // Gain scales both.
    m = MeterMath::measure (buf, 8, 2.0f);
    BP_CHECK_NEAR (m.peak, 1.0f, 0.0001f);
    BP_CHECK_NEAR (m.rms, 1.0f, 0.0001f);

    // A single spike: peak 1, rms 1/sqrt(16).
    juce::AudioBuffer<float> spike (1, 16);
    spike.clear();
    spike.setSample (0, 0, 1.0f);
    m = MeterMath::measure (spike, 16, 1.0f);
    BP_CHECK_NEAR (m.peak, 1.0f, 0.0001f);
    BP_CHECK_NEAR (m.rms, 1.0f / std::sqrt (16.0f), 0.0001f);

    // No samples -> zeros.
    m = MeterMath::measure (buf, 0, 1.0f);
    BP_CHECK_NEAR (m.peak, 0.0f, 0.0001f);
    BP_CHECK_NEAR (m.rms, 0.0f, 0.0001f);
}

BP_TEST (MeterMath_smoothsAndDecays)
{
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.0f, 1.0f, 1.0f), 1.0f, 0.0001f);
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.0f, 1.0f, 2.0f), 0.5f, 0.0001f);
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.5f, 1.0f, 2.0f), 0.75f, 0.0001f);
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.25f, 1.0f, 8.0f), 0.25f + 0.75f / 8.0f, 0.0001f);
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.3f, 1.0f, 0.0f), 1.0f, 0.0001f);

    BP_CHECK_NEAR (MeterMath::blockPeakDecay, 0.95f, 0.0001f);
    BP_CHECK_NEAR (MeterMath::timerPeakDecay, 0.92f, 0.0001f);
}

BP_TEST (MeterMath_measureIgnoresNonFiniteSamples)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // A mix of one finite 0.5 and non-finite samples: the non-finite ones
    // contribute 0, so peak is 0.5 and both results stay finite.
    juce::AudioBuffer<float> mixed (2, 4);
    mixed.clear();
    mixed.setSample (0, 0, nan);
    mixed.setSample (0, 1, 0.5f);
    mixed.setSample (1, 0, inf);
    mixed.setSample (1, 1, -inf);

    auto m = MeterMath::measure (mixed, 4, 1.0f);
    BP_CHECK (std::isfinite (m.peak));
    BP_CHECK (std::isfinite (m.rms));
    BP_CHECK_NEAR (m.peak, 0.5f, 0.0001f);

    // All non-finite: peak and rms are exactly zero.
    juce::AudioBuffer<float> allBad (2, 2);
    allBad.clear();
    allBad.setSample (0, 0, nan);
    allBad.setSample (0, 1, inf);
    allBad.setSample (1, 0, -inf);
    allBad.setSample (1, 1, nan);

    m = MeterMath::measure (allBad, 2, 1.0f);
    BP_CHECK (std::isfinite (m.peak));
    BP_CHECK (std::isfinite (m.rms));
    BP_CHECK_EQ (m.peak, 0.0f);
    BP_CHECK_EQ (m.rms, 0.0f);
}

BP_TEST (MeterMath_smoothLevelTreatsNonFiniteAsZero)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    for (const float bad : { nan, inf, -inf })
    {
        // Non-finite previous or target returns finite exactly-zero.
        const float a = MeterMath::smoothLevel (bad, 1.0f, 2.0f);
        const float b = MeterMath::smoothLevel (0.0f, bad, 2.0f);
        BP_CHECK_EQ (a, 0.0f);
        BP_CHECK_EQ (b, 0.0f);
        BP_CHECK (std::isfinite (a));
        BP_CHECK (std::isfinite (b));
    }

    // A non-finite call does not poison the following one.
    const float recovered = MeterMath::smoothLevel (MeterMath::smoothLevel (0.0f, nan, 2.0f), 1.0f, 2.0f);
    BP_CHECK_NEAR (recovered, 0.5f, 0.0001f);
}

BP_TEST (MeterMath_nonFiniteSamplesAreIgnored)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    juce::AudioBuffer<float> buf (1, 4);
    buf.setSample (0, 0, 0.5f);
    buf.setSample (0, 1, nan);
    buf.setSample (0, 2, inf);
    buf.setSample (0, 3, 0.5f);

    const auto m = MeterMath::measure (buf, 4, 1.0f);
    BP_CHECK (std::isfinite (m.peak));
    BP_CHECK (std::isfinite (m.rms));
    // Only the two finite 0.5 samples count: peak and rms are both 0.5.
    BP_CHECK_NEAR (m.peak, 0.5f, 0.0001f);
    BP_CHECK_NEAR (m.rms, 0.5f, 0.0001f);

    // A buffer of only non-finite samples measures silence.
    juce::AudioBuffer<float> bad (1, 2);
    bad.setSample (0, 0, inf);
    bad.setSample (0, 1, nan);
    const auto m2 = MeterMath::measure (bad, 2, 1.0f);
    BP_CHECK_NEAR (m2.peak, 0.0f, 0.0001f);
    BP_CHECK_NEAR (m2.rms, 0.0f, 0.0001f);
}

BP_TEST (MeterMath_smoothIgnoresNonFinite)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    BP_CHECK (std::isfinite (MeterMath::smoothLevel (0.5f, nan, 2.0f)));
    BP_CHECK (std::isfinite (MeterMath::smoothLevel (0.5f, inf, 2.0f)));
    BP_CHECK (std::isfinite (MeterMath::smoothLevel (nan, 1.0f, 2.0f)));

    // Finite behaviour is unchanged.
    BP_CHECK_NEAR (MeterMath::smoothLevel (0.5f, 1.0f, 2.0f), 0.75f, 0.0001f);
}
