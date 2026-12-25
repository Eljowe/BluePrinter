#include "TestRunner.h"
#include "StepSequencer.h"

#include <vector>

BP_TEST (StepSequencer_firesFourOnFloorWithMatchingNoteOffs)
{
    StepSequencer seq;
    seq.setLaneConfig (0, "Kick", StepSequencer::LaneMode::Drum,
                       StepSequencer::TargetKind::Chain, "chain0", 10, 36);
    seq.fillFourOnFloor (0, 0, 36);
    seq.setRunning (true);

    // 120 BPM at 48000 Hz -> 16th note = 6000 samples, 1 bar = 96000 samples.
    std::vector<StepSequencer::NoteEvent> events;
    const int blockSize = 512;
    for (int64_t pos = 0; pos < 96000; pos += blockSize)
    {
        const int n = static_cast<int> (juce::jmin<int64_t> (blockSize, 96000 - pos));
        seq.advanceBlock (pos, n, 48000.0, 120.0,
            [&events] (const StepSequencer::NoteEvent& ev, const juce::String&)
            {
                events.push_back (ev);
            });
    }

    int noteOns = 0;
    int noteOffs = 0;
    for (const auto& ev : events)
    {
        BP_CHECK_EQ (ev.note, 36);
        BP_CHECK_EQ (ev.midiChannel, 10);
        if (ev.isNoteOn) ++noteOns;
        else ++noteOffs;
    }

    BP_CHECK_EQ (noteOns, 4);
    BP_CHECK_EQ (noteOffs, 4);
}

BP_TEST (StepSequencer_queuesPatternSwitchOnNextBarDownbeat)
{
    StepSequencer seq;
    seq.setLaneConfig (0, "Kick", StepSequencer::LaneMode::Drum,
                       StepSequencer::TargetKind::MidiOut, "", 1, 36);
    seq.fillFourOnFloor (0, 0, 36); // pattern A
    seq.fillOffbeatHats (0, 1, 42); // pattern B
    seq.setRunning (true);

    // Advance 1 step into bar 0 (6000 samples at 120 BPM / 48 kHz).
    seq.advanceBlock (0, 1024, 48000.0, 120.0, nullptr);
    BP_CHECK_EQ (seq.getActivePattern(), 0);

    // Queue pattern B mid-bar: must remain on pattern A until step 16 (sample 96000).
    seq.queuePattern (1);
    BP_CHECK_EQ (seq.getActivePattern(), 0);
    BP_CHECK_EQ (seq.getQueuedPattern(), 1);

    // Advance up to sample 95000: still pattern A.
    for (int64_t pos = 1024; pos < 95000; pos += 512)
        seq.advanceBlock (pos, 512, 48000.0, 120.0, nullptr);
    BP_CHECK_EQ (seq.getActivePattern(), 0);

    // Cross bar 1 downbeat (sample 96000): switches to pattern B.
    seq.advanceBlock (95000, 2000, 48000.0, 120.0, nullptr);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
    BP_CHECK_EQ (seq.getQueuedPattern(), -1);
}

BP_TEST (StepSequencer_euclideanAndRollingBassGeneratorsAndJsonRoundTrip)
{
    StepSequencer seq;
    seq.fillEuclidean (2, 0, 5, 16, 0, 39);
    seq.fillRollingBass (3, 0, 36);

    const auto percLane = seq.getLaneCopy (2);
    int hits = 0;
    for (int i = 0; i < 16; ++i)
        if (percLane.patterns[0].steps[static_cast<size_t> (i)].active)
            ++hits;
    BP_CHECK_EQ (hits, 5);

    const auto bassLane = seq.getLaneCopy (3);
    BP_CHECK (! bassLane.patterns[0].steps[0].active); // rests on kick
    BP_CHECK (bassLane.patterns[0].steps[1].active);
    BP_CHECK_EQ (bassLane.patterns[0].steps[14].note, 48); // octave jump

    // Round-trip through JSON var.
    const auto saved = seq.toVar();
    StepSequencer restored;
    restored.fromVar (saved);
    const auto restoredBass = restored.getLaneCopy (3);
    BP_CHECK_EQ (restoredBass.patterns[0].steps[14].note, 48);
    BP_CHECK (restoredBass.patterns[0].steps[14].accent);
}
