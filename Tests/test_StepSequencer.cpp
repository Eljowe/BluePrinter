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

BP_TEST (StepSequencer_dynamicLanesAndLiveNoteAudition)
{
    StepSequencer seq;
    BP_CHECK_EQ (seq.getNumLanes(), 4);

    // Clone lane 0 (Kick) into a sub-row sharing the same target chain.
    seq.setLaneConfig (0, "PLAY Kick", StepSequencer::LaneMode::Drum,
                       StepSequencer::TargetKind::Chain, "chain2", 10, 36);
    const int subIdx = seq.addLane (0);
    BP_CHECK_EQ (subIdx, 4);
    BP_CHECK_EQ (seq.getNumLanes(), 5);
    const auto sub = seq.getLaneCopy (subIdx);
    BP_CHECK_EQ (sub.targetChainId, juce::String ("chain2"));
    BP_CHECK_EQ (sub.defaultNote, 38);

    // Live note preview works even when the sequencer clock is stopped.
    seq.triggerPreviewNote (subIdx, 38, 110);
    std::vector<StepSequencer::NoteEvent> previewEvents;
    for (int i = 0; i < 20; ++i)
    {
        seq.processPreview (512, 48000.0,
            [&previewEvents] (const StepSequencer::NoteEvent& ev, const juce::String&)
            {
                previewEvents.push_back (ev);
            });
    }
    BP_CHECK_EQ (static_cast<int> (previewEvents.size()), 2);
    BP_CHECK (previewEvents[0].isNoteOn);
    BP_CHECK_EQ (previewEvents[0].note, 38);
    BP_CHECK (! previewEvents[1].isNoteOn);

    BP_CHECK (seq.removeLane (subIdx));
    BP_CHECK_EQ (seq.getNumLanes(), 4);
}

BP_TEST (StepSequencer_firesStepZeroOnRestartImmediately)
{
    StepSequencer seq;
    seq.fillFourOnFloor (0, 0, 36);
    seq.setRunning (true);

    // Run partway into bar 1.
    seq.advanceBlock (0, 512, 48000.0, 120.0, nullptr);
    seq.advanceBlock (6000, 512, 48000.0, 120.0, nullptr);

    // Stop and restart: step 0 MUST fire on the very first block at pos=0.
    seq.setRunning (false);
    seq.resetPhase();
    seq.setRunning (true);

    int firstBlockNoteOns = 0;
    seq.advanceBlock (0, 512, 48000.0, 120.0,
        [&firstBlockNoteOns] (const StepSequencer::NoteEvent& ev, const juce::String&)
        {
            if (ev.isNoteOn && ev.sampleOffset == 0)
                ++firstBlockNoteOns;
        });
    BP_CHECK_EQ (firstBlockNoteOns, 1);
}

BP_TEST (StepSequencer_polyphonicChordsAndLiveMidiCapture)
{
    StepSequencer seq;
    seq.setLaneConfig (3, "Keys", StepSequencer::LaneMode::Melodic,
                       StepSequencer::TargetKind::Chain, "chain1", 1, 60);

    // Draw a C minor triad (C4=60, Eb4=63, G4=67) on step 0, 2 steps long.
    BP_CHECK (seq.togglePolyNote (3, 0, 0, 60, 2, 100));
    BP_CHECK (seq.togglePolyNote (3, 0, 0, 63, 2, 100));
    BP_CHECK (seq.togglePolyNote (3, 0, 0, 67, 2, 100));

    seq.setRunning (true);
    int noteOns = 0;
    int noteOffs = 0;
    // 120 BPM at 48 kHz -> 16th = 6000 samples; 2 steps = 12000 samples.
    for (int64_t pos = 0; pos < 18000; pos += 512)
    {
        const int n = static_cast<int> (juce::jmin<int64_t> (512, 18000 - pos));
        seq.advanceBlock (pos, n, 48000.0, 120.0,
            [&noteOns, &noteOffs] (const StepSequencer::NoteEvent& ev, const juce::String&)
            {
                if (ev.isNoteOn) ++noteOns;
                else ++noteOffs;
            });
    }
    BP_CHECK_EQ (noteOns, 3);
    BP_CHECK_EQ (noteOffs, 3);

    // Live MIDI keyboard overdub capture: arm lane 3, play D4 (62) from step 4 to step 6.
    seq.setRecordArmedLane (3);
    juce::MidiBuffer onBuf;
    onBuf.addEvent (juce::MidiMessage::noteOn (1, 62, (juce::uint8) 105), 0);
    seq.captureLiveMidi (onBuf, 24000, 512, 48000.0, 120.0); // step 4

    juce::MidiBuffer offBuf;
    offBuf.addEvent (juce::MidiMessage::noteOff (1, 62), 0);
    seq.captureLiveMidi (offBuf, 36000, 512, 48000.0, 120.0); // step 6 (length 2)

    BP_CHECK (seq.drainRecordedNotes());

    // Round-trip through JSON var and verify all 4 polyNotes survived.
    const auto saved = seq.toVar();
    StepSequencer restored;
    restored.fromVar (saved);
    const auto lane = restored.getLaneCopy (3);
    int activePoly = 0;
    bool foundD4 = false;
    for (const auto& pn : lane.patterns[0].polyNotes)
    {
        if (! pn.active) continue;
        ++activePoly;
        if (pn.step == 4 && pn.note == 62 && pn.lengthSteps == 2)
            foundD4 = true;
    }
    BP_CHECK_EQ (activePoly, 4);
    BP_CHECK (foundD4);

    // Extend D4 from 2 steps to 6 steps via setPolyNote, then shorten to 1 step.
    BP_CHECK (restored.setPolyNote (3, 0, 4, 62, 6, 110));
    auto updated = restored.getLaneCopy (3);
    int d4Len = 0;
    for (const auto& pn : updated.patterns[0].polyNotes)
        if (pn.active && pn.step == 4 && pn.note == 62)
            d4Len = pn.lengthSteps;
    BP_CHECK_EQ (d4Len, 6);

    BP_CHECK (restored.setPolyNote (3, 0, 4, 62, 1, 110));
    updated = restored.getLaneCopy (3);
    for (const auto& pn : updated.patterns[0].polyNotes)
        if (pn.active && pn.step == 4 && pn.note == 62)
            d4Len = pn.lengthSteps;
    BP_CHECK_EQ (d4Len, 1);
}
