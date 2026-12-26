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

BP_TEST (StepSequencer_transposePatternShiftsActiveNotesAndClamps)
{
    StepSequencer seq;
    seq.setLaneConfig (0, "Keys", StepSequencer::LaneMode::Melodic,
                       StepSequencer::TargetKind::Chain, "chain0", 1, 60);

    const auto makeStep = [] (bool active, int note)
    {
        StepSequencer::Step st;
        st.active = active;
        st.note = note;
        st.velocity = 100;
        st.accent = false;
        st.gateFraction = 0.5f;
        return st;
    };

    seq.setStep (0, 0, 0, makeStep (true, 60));   // active -> transposes
    seq.setStep (0, 0, 1, makeStep (false, 62));  // inactive -> untouched
    seq.setStep (0, 0, 2, makeStep (true, 120));  // clamps at 127 on +12
    seq.setStep (0, 0, 3, makeStep (true, 5));    // clamps at 0 on -12
    // Pattern A (index 1) must not be affected by transposing pattern 0.
    seq.setStep (0, 1, 0, makeStep (true, 60));
    BP_CHECK (seq.setPolyNote (0, 0, 4, 64, 2, 100));
    BP_CHECK (seq.setPolyNote (0, 0, 5, 126, 1, 90));

    BP_CHECK (seq.transposePattern (0, 0, 12));
    auto lane = seq.getLaneCopy (0);
    const auto& pat = lane.patterns[0];
    BP_CHECK_EQ (pat.steps[0].note, 72);
    BP_CHECK_EQ (pat.steps[1].note, 62); // inactive step unchanged
    BP_CHECK_EQ (pat.steps[2].note, 127); // clamped high
    BP_CHECK_EQ (pat.steps[3].note, 17); // 5 + 12
    BP_CHECK_EQ (lane.patterns[1].steps[0].note, 60); // other pattern untouched

    bool found64to76 = false;
    bool found126to127 = false;
    for (const auto& pn : pat.polyNotes)
    {
        if (! pn.active) continue;
        if (pn.step == 4 && pn.note == 76 && pn.lengthSteps == 2)
            found64to76 = true;
        if (pn.step == 5 && pn.note == 127)
            found126to127 = true;
    }
    BP_CHECK (found64to76);
    BP_CHECK (found126to127);

    // A fresh low active step exercises the low clamp on the way back down.
    seq.setStep (0, 0, 6, makeStep (true, 5));
    BP_CHECK (seq.transposePattern (0, 0, -12));
    lane = seq.getLaneCopy (0);
    BP_CHECK_EQ (lane.patterns[0].steps[0].note, 60);
    BP_CHECK_EQ (lane.patterns[0].steps[3].note, 5); // 17 - 12
    BP_CHECK_EQ (lane.patterns[0].steps[6].note, 0); // clamped low (5 - 12)

    bool found76to64 = false;
    for (const auto& pn : lane.patterns[0].polyNotes)
        if (pn.active && pn.step == 4 && pn.note == 64)
            found76to64 = true;
    BP_CHECK (found76to64);

    // Out-of-range lane/pattern are rejected.
    BP_CHECK (! seq.transposePattern (-1, 0, 1));
    BP_CHECK (! seq.transposePattern (0, StepSequencer::maxPatterns, 1));
    BP_CHECK (! seq.transposePattern (StepSequencer::maxLanes, 0, 1));
}

BP_TEST (StepSequencer_copyBarCopiesStepsAndPolyNotesAndExpandsLength)
{
    StepSequencer seq;
    seq.setLaneConfig (0, "Keys", StepSequencer::LaneMode::Melodic,
                       StepSequencer::TargetKind::Chain, "chain0", 1, 60);

    const auto makeStep = [] (bool active, int note)
    {
        StepSequencer::Step st;
        st.active = active;
        st.note = note;
        st.velocity = 100;
        st.accent = false;
        st.gateFraction = 0.5f;
        return st;
    };

    // Source bar 0 (steps 0..15) and a pre-filled destination bar 1 (16..31)
    // that the copy must replace, plus a bar-2 note that must survive.
    seq.setStep (0, 0, 0, makeStep (true, 60));
    seq.setStep (0, 0, 2, makeStep (true, 62));
    seq.setStep (0, 0, 16, makeStep (true, 70));
    seq.setStep (0, 0, 17, makeStep (true, 71));
    BP_CHECK (seq.setPolyNote (0, 0, 0, 60, 2, 100));
    BP_CHECK (seq.setPolyNote (0, 0, 4, 64, 4, 95));
    BP_CHECK (seq.setPolyNote (0, 0, 16, 70, 1, 100));
    BP_CHECK (seq.setPolyNote (0, 0, 20, 72, 1, 100));
    BP_CHECK (seq.setPolyNote (0, 0, 32, 67, 3, 100));

    BP_CHECK_EQ (seq.getLaneCopy (0).patterns[0].lengthSteps, 16);
    BP_CHECK (seq.copyBar (0, 0, 0, 1));

    auto lane = seq.getLaneCopy (0);
    const auto& pat = lane.patterns[0];
    // Destination beyond the old length expands the pattern to 2 bars.
    BP_CHECK_EQ (pat.lengthSteps, 32);
    // Steps: source copied over the destination (including its rests).
    BP_CHECK (pat.steps[16].active);
    BP_CHECK_EQ (pat.steps[16].note, 60);
    BP_CHECK (! pat.steps[17].active); // was active 71 before the copy
    BP_CHECK (pat.steps[18].active);
    BP_CHECK_EQ (pat.steps[18].note, 62);
    // Source bar itself is unchanged.
    BP_CHECK (pat.steps[0].active);
    BP_CHECK_EQ (pat.steps[0].note, 60);

    int activePolyInBar1 = 0;
    bool foundShifted60 = false;
    bool foundShifted64 = false;
    bool foundStale70 = false;
    bool foundStale72 = false;
    bool foundBar2Note = false;
    for (const auto& pn : pat.polyNotes)
    {
        if (! pn.active) continue;
        if (pn.step >= 16 && pn.step < 32)
        {
            ++activePolyInBar1;
            if (pn.step == 16 && pn.note == 60 && pn.lengthSteps == 2)
                foundShifted60 = true;
            if (pn.step == 20 && pn.note == 64 && pn.lengthSteps == 4)
                foundShifted64 = true;
            if (pn.note == 70 || pn.note == 72)
            {
                if (pn.note == 70) foundStale70 = true;
                else foundStale72 = true;
            }
        }
        if (pn.step == 32 && pn.note == 67 && pn.lengthSteps == 3)
            foundBar2Note = true;
    }
    BP_CHECK_EQ (activePolyInBar1, 2);
    BP_CHECK (foundShifted60);
    BP_CHECK (foundShifted64);
    BP_CHECK (! foundStale70);
    BP_CHECK (! foundStale72);
    BP_CHECK (foundBar2Note); // other bars untouched

    // Copying bar 1 -> bar 3 expands to the full 4 bars (maxSteps).
    BP_CHECK (seq.copyBar (0, 0, 1, 3));
    lane = seq.getLaneCopy (0);
    BP_CHECK_EQ (lane.patterns[0].lengthSteps, StepSequencer::maxSteps);
    BP_CHECK (lane.patterns[0].steps[48].active);
    BP_CHECK_EQ (lane.patterns[0].steps[48].note, 60);
    bool foundBar3Poly = false;
    for (const auto& pn : lane.patterns[0].polyNotes)
        if (pn.active && pn.step == 48 && pn.note == 60)
            foundBar3Poly = true;
    BP_CHECK (foundBar3Poly);

    // Self-copy is a no-op in effect (source snapshot survives the replace).
    BP_CHECK (seq.copyBar (0, 0, 1, 1));
    lane = seq.getLaneCopy (0);
    BP_CHECK_EQ (lane.patterns[0].steps[16].note, 60);
    int activePolyAfterSelfCopy = 0;
    for (const auto& pn : lane.patterns[0].polyNotes)
        if (pn.active && pn.step >= 16 && pn.step < 32)
            ++activePolyAfterSelfCopy;
    BP_CHECK_EQ (activePolyAfterSelfCopy, 2);

    // Out-of-range lane/pattern/bar are rejected.
    BP_CHECK (! seq.copyBar (-1, 0, 0, 1));
    BP_CHECK (! seq.copyBar (0, StepSequencer::maxPatterns, 0, 1));
    BP_CHECK (! seq.copyBar (0, 0, -1, 1));
    BP_CHECK (! seq.copyBar (0, 0, 0, StepSequencer::maxSteps / 16));
}

BP_TEST (JamSetStore_richMetadataRoundTripAndBackwardCompat)
{
    // Bug 1 regression: the default-constructed store must always resolve to
    // the real jam-sets folder, never an empty File (sets "disappearing" on
    // startup when getJamStateSnapshot ran before any lazy directory setup).
    JamSetStore defaultStore;
    BP_CHECK (defaultStore.getDirectory() != juce::File());
    BP_CHECK_EQ (defaultStore.getDirectory().getFileName(), juce::String ("jam-sets"));

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("bp-jam-set-test-" + juce::Uuid().toString());
    BP_CHECK (dir.createDirectory());
    JamSetStore store (dir);

    // --- Save & load with all rich metadata ---------------------------------
    StepSequencer seq;
    seq.fillFourOnFloor (0, 0, 36);

    JamSetDocument doc;
    doc.id = "";
    doc.name = "Acid Jam";
    doc.bpm = 132.0;
    doc.key = "A minor";
    doc.color = "purple";
    doc.tags = "acid, 128, live";
    doc.comments = "Peak-time opener";
    doc.favourite = true;
    doc.sequencerState = seq.toVar();
    doc.loopLaneBars = { 2, 4, 4, 8 };

    juce::String outId, error;
    BP_CHECK (store.saveSet (doc, outId, error));
    BP_CHECK_EQ (outId, juce::String ("acid-jam"));

    const auto listed = store.listSets();
    BP_CHECK_EQ (static_cast<int> (listed.size()), 1);
    if (! listed.empty())
    {
        BP_CHECK_EQ (listed[0].id, juce::String ("acid-jam"));
        BP_CHECK_EQ (listed[0].key, juce::String ("A minor"));
        BP_CHECK_EQ (listed[0].color, juce::String ("purple"));
        BP_CHECK_EQ (listed[0].tags, juce::String ("acid, 128, live"));
        BP_CHECK_EQ (listed[0].comments, juce::String ("Peak-time opener"));
        BP_CHECK (listed[0].favourite);
        BP_CHECK (listed[0].updatedAt.isNotEmpty());
    }

    JamSetDocument loaded;
    BP_CHECK (store.loadSet (outId, loaded, error));
    BP_CHECK_EQ (loaded.id, juce::String ("acid-jam"));
    BP_CHECK_EQ (loaded.name, juce::String ("Acid Jam"));
    BP_CHECK_NEAR (loaded.bpm, 132.0, 0.001);
    BP_CHECK_EQ (loaded.key, juce::String ("A minor"));
    BP_CHECK_EQ (loaded.color, juce::String ("purple"));
    BP_CHECK_EQ (loaded.tags, juce::String ("acid, 128, live"));
    BP_CHECK_EQ (loaded.comments, juce::String ("Peak-time opener"));
    BP_CHECK (loaded.favourite);
    BP_CHECK (loaded.updatedAt.isNotEmpty());
    BP_CHECK_EQ (loaded.loopLaneBars[0], 2);
    BP_CHECK_EQ (loaded.loopLaneBars[3], 8);

    StepSequencer restoredSeq;
    restoredSeq.fromVar (loaded.sequencerState);
    BP_CHECK (restoredSeq.getLaneCopy (0).patterns[0].steps[0].active);
    BP_CHECK (! restoredSeq.getLaneCopy (0).patterns[0].steps[1].active);

    // --- A second new set with the same name must not overwrite the first ---
    JamSetDocument second;
    second.id = "";
    second.name = "Acid Jam";
    second.bpm = 140.0;
    second.comments = "Second take";
    second.sequencerState = seq.toVar();
    second.loopLaneBars = { 4, 4, 4, 4 };

    juce::String secondId;
    BP_CHECK (store.saveSet (second, secondId, error));
    BP_CHECK_EQ (secondId, juce::String ("acid-jam-2"));

    JamSetDocument loadedFirst, loadedSecond;
    BP_CHECK (store.loadSet (outId, loadedFirst, error));
    BP_CHECK (store.loadSet (secondId, loadedSecond, error));
    BP_CHECK_NEAR (loadedFirst.bpm, 132.0, 0.001);
    BP_CHECK_EQ (loadedFirst.comments, juce::String ("Peak-time opener"));
    BP_CHECK_NEAR (loadedSecond.bpm, 140.0, 0.001);
    BP_CHECK_EQ (loadedSecond.comments, juce::String ("Second take"));
    BP_CHECK_EQ (static_cast<int> (store.listSets().size()), 2);

    // --- updateSetMeta preserves bpm / sequencer / loopLaneBars -------------
    BP_CHECK (store.updateSetMeta (outId, "Acid Jam Renamed", "C major", "blue",
                                   "revised, studio", "Updated notes", false, error));

    JamSetDocument afterMeta;
    BP_CHECK (store.loadSet (outId, afterMeta, error));
    BP_CHECK_EQ (afterMeta.name, juce::String ("Acid Jam Renamed"));
    BP_CHECK_EQ (afterMeta.key, juce::String ("C major"));
    BP_CHECK_EQ (afterMeta.color, juce::String ("blue"));
    BP_CHECK_EQ (afterMeta.tags, juce::String ("revised, studio"));
    BP_CHECK_EQ (afterMeta.comments, juce::String ("Updated notes"));
    BP_CHECK (! afterMeta.favourite);
    BP_CHECK (afterMeta.updatedAt.isNotEmpty());
    BP_CHECK_NEAR (afterMeta.bpm, 132.0, 0.001);
    BP_CHECK_EQ (afterMeta.loopLaneBars[0], 2);
    BP_CHECK_EQ (afterMeta.loopLaneBars[3], 8);

    StepSequencer restoredAfterMeta;
    restoredAfterMeta.fromVar (afterMeta.sequencerState);
    BP_CHECK (restoredAfterMeta.getLaneCopy (0).patterns[0].steps[0].active);
    BP_CHECK_EQ (restoredAfterMeta.getLaneCopy (0).patterns[0].steps[0].note, 36);

    // Favourites sort first in listSets.
    BP_CHECK (store.updateSetMeta (secondId, "Acid Jam", "", "", "", "Second take", true, error));
    const auto sorted = store.listSets();
    BP_CHECK_EQ (static_cast<int> (sorted.size()), 2);
    if (! sorted.empty())
    {
        BP_CHECK_EQ (sorted[0].id, secondId);
        BP_CHECK (sorted[0].favourite);
    }

    // updateSetMeta on a missing set fails cleanly.
    juce::String metaError;
    BP_CHECK (! store.updateSetMeta ("no-such-set", "Nope", "", "", "", "", false, metaError));
    BP_CHECK (metaError.isNotEmpty());

    // --- Backward-compatible loading of a minimal v1 JSON file --------------
    const auto legacyFile = dir.getChildFile ("testi.json");
    BP_CHECK (legacyFile.replaceWithText (
        "{\"version\":1,\"id\":\"testi\",\"name\":\"Testi\",\"bpm\":120,"
        "\"loopLaneBars\":[2,2,4,4]}"));

    JamSetDocument legacy;
    BP_CHECK (store.loadSet ("testi", legacy, error));
    BP_CHECK_EQ (legacy.name, juce::String ("Testi"));
    BP_CHECK_NEAR (legacy.bpm, 120.0, 0.001);
    BP_CHECK (legacy.key.isEmpty());
    BP_CHECK (legacy.color.isEmpty());
    BP_CHECK (legacy.tags.isEmpty());
    BP_CHECK (legacy.comments.isEmpty());
    BP_CHECK (! legacy.favourite);
    BP_CHECK (legacy.updatedAt.isNotEmpty()); // falls back to the file mtime
    BP_CHECK_EQ (legacy.loopLaneBars[0], 2);
    BP_CHECK_EQ (legacy.loopLaneBars[2], 4);

    bool foundLegacy = false;
    for (const auto& s : store.listSets())
    {
        if (s.id == "testi")
        {
            foundLegacy = true;
            BP_CHECK (s.key.isEmpty());
            BP_CHECK (! s.favourite);
            BP_CHECK (s.updatedAt.isNotEmpty());
        }
    }
    BP_CHECK (foundLegacy);

    dir.deleteRecursively();
}

BP_TEST (JamSetStore_loopLaneNamesPersistenceAndBackwardCompat)
{
    // A fresh document defaults to the built-in loop lane names.
    JamSetDocument defaults;
    BP_CHECK_EQ (defaults.loopLaneNames[0], juce::String ("Bass"));
    BP_CHECK_EQ (defaults.loopLaneNames[1], juce::String ("Guitar"));
    BP_CHECK_EQ (defaults.loopLaneNames[2], juce::String ("Lead"));
    BP_CHECK_EQ (defaults.loopLaneNames[3], juce::String ("Texture"));

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("bp-jam-lane-names-test-" + juce::Uuid().toString());
    BP_CHECK (dir.createDirectory());
    JamSetStore store (dir);

    // --- Custom lane names round-trip through save/load --------------------
    JamSetDocument doc;
    doc.id = "";
    doc.name = "Lane Names Jam";
    doc.bpm = 124.0;
    doc.loopLaneNames = { "Sub Bass", "Rhythm", "Lead Synth", "Pad" };

    juce::String outId, error;
    BP_CHECK (store.saveSet (doc, outId, error));
    BP_CHECK_EQ (outId, juce::String ("lane-names-jam"));

    JamSetDocument loaded;
    BP_CHECK (store.loadSet (outId, loaded, error));
    BP_CHECK_EQ (loaded.loopLaneNames[0], juce::String ("Sub Bass"));
    BP_CHECK_EQ (loaded.loopLaneNames[1], juce::String ("Rhythm"));
    BP_CHECK_EQ (loaded.loopLaneNames[2], juce::String ("Lead Synth"));
    BP_CHECK_EQ (loaded.loopLaneNames[3], juce::String ("Pad"));

    // --- updateSetMeta preserves the custom lane names ---------------------
    BP_CHECK (store.updateSetMeta (outId, "Lane Names Renamed", "", "", "", "", false, error));

    JamSetDocument afterMeta;
    BP_CHECK (store.loadSet (outId, afterMeta, error));
    BP_CHECK_EQ (afterMeta.loopLaneNames[0], juce::String ("Sub Bass"));
    BP_CHECK_EQ (afterMeta.loopLaneNames[3], juce::String ("Pad"));

    // --- An empty saved entry falls back to that lane's default ------------
    JamSetDocument blankEntry;
    blankEntry.id = outId;
    blankEntry.name = "Lane Names Renamed";
    blankEntry.loopLaneNames = { "", "Rhythm", "", "Pad" };
    BP_CHECK (store.saveSet (blankEntry, outId, error));

    JamSetDocument loadedBlank;
    BP_CHECK (store.loadSet (outId, loadedBlank, error));
    BP_CHECK_EQ (loadedBlank.loopLaneNames[0], juce::String ("Bass"));
    BP_CHECK_EQ (loadedBlank.loopLaneNames[1], juce::String ("Rhythm"));
    BP_CHECK_EQ (loadedBlank.loopLaneNames[2], juce::String ("Lead"));
    BP_CHECK_EQ (loadedBlank.loopLaneNames[3], juce::String ("Pad"));

    // --- Backward-compatible: a legacy set without loopLaneNames -----------
    const auto legacyFile = dir.getChildFile ("legacy-lanes.json");
    BP_CHECK (legacyFile.replaceWithText (
        "{\"version\":1,\"id\":\"legacy-lanes\",\"name\":\"Legacy Lanes\",\"bpm\":120}"));

    JamSetDocument legacy;
    BP_CHECK (store.loadSet ("legacy-lanes", legacy, error));
    BP_CHECK_EQ (legacy.loopLaneNames[0], juce::String ("Bass"));
    BP_CHECK_EQ (legacy.loopLaneNames[1], juce::String ("Guitar"));
    BP_CHECK_EQ (legacy.loopLaneNames[2], juce::String ("Lead"));
    BP_CHECK_EQ (legacy.loopLaneNames[3], juce::String ("Texture"));

    dir.deleteRecursively();
}

BP_TEST (StepSequencer_patternChainAdvancesAfterBarCounts)
{
    StepSequencer seq;
    // A plays 1 bar, B plays 2 bars, C/D are skipped in the chain.
    seq.setPatternChainBars (0, 1);
    seq.setPatternChainBars (1, 2);
    seq.setPatternChainBars (2, 0);
    seq.setPatternChainBars (3, 0);
    seq.setPatternChainEnabled (true);
    BP_CHECK (seq.isPatternChainEnabled());

    seq.setRunning (true);
    seq.resetPhase();

    // 120 BPM at 48 kHz -> 1 bar = 96000 samples. advanceTo stops exactly at
    // the target sample, so a bar boundary at the target is only processed
    // once the next block (starting at that sample) has run.
    int64_t pos = 0;
    const auto advanceTo = [&] (int64_t target)
    {
        while (pos < target)
        {
            const int n = static_cast<int> (juce::jmin<int64_t> (512, target - pos));
            seq.advanceBlock (pos, n, 48000.0, 120.0, nullptr);
            pos += n;
        }
    };

    // Bar 0: pattern A (its 1 bar).
    advanceTo (96000);
    BP_CHECK_EQ (seq.getActivePattern(), 0);
    // Bar 1: crossing sample 96000 advances A -> B.
    advanceTo (96512);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
    // Bar 2: B's second bar — the step-32 boundary only counts 1 of B's 2 bars.
    advanceTo (192000);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
    advanceTo (192512);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
    // Bar 3: B has played 2 bars, so the chain wraps back to A.
    advanceTo (288000);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
    advanceTo (288512);
    BP_CHECK_EQ (seq.getActivePattern(), 0);
    // Bar 4: A again plays its single bar before advancing to B.
    advanceTo (384000);
    BP_CHECK_EQ (seq.getActivePattern(), 0);
    advanceTo (384512);
    BP_CHECK_EQ (seq.getActivePattern(), 1);
}

BP_TEST (StepSequencer_patternChainSerializationRoundTrip)
{
    StepSequencer seq;
    seq.setPatternChainEnabled (true);
    seq.setPatternChainBars (0, 3);
    seq.setPatternChainBars (1, 1);
    seq.setPatternChainBars (2, 99);  // clamped to 16
    seq.setPatternChainBars (3, -5);  // clamped to 0
    BP_CHECK_EQ (seq.getPatternChainBars (0), 3);
    BP_CHECK_EQ (seq.getPatternChainBars (1), 1);
    BP_CHECK_EQ (seq.getPatternChainBars (2), 16);
    BP_CHECK_EQ (seq.getPatternChainBars (3), 0);
    // Out-of-range patterns are ignored / read back as 0.
    seq.setPatternChainBars (4, 5);
    seq.setPatternChainBars (-1, 5);
    BP_CHECK_EQ (seq.getPatternChainBars (4), 0);
    BP_CHECK_EQ (seq.getPatternChainBars (-1), 0);

    const auto saved = seq.toVar();
    StepSequencer restored;
    restored.fromVar (saved);
    BP_CHECK (restored.isPatternChainEnabled());
    BP_CHECK_EQ (restored.getPatternChainBars (0), 3);
    BP_CHECK_EQ (restored.getPatternChainBars (1), 1);
    BP_CHECK_EQ (restored.getPatternChainBars (2), 16);
    BP_CHECK_EQ (restored.getPatternChainBars (3), 0);

    // Backward compatible: a state without chain fields restores the defaults
    // (disabled, { 2, 2, 0, 0 }) even over a sequencer that had them changed.
    StepSequencer legacyRestored;
    legacyRestored.setPatternChainEnabled (true);
    legacyRestored.setPatternChainBars (0, 9);
    auto* legacyObj = new juce::DynamicObject();
    legacyObj->setProperty ("version", 1);
    legacyRestored.fromVar (juce::var (legacyObj));
    BP_CHECK (! legacyRestored.isPatternChainEnabled());
    BP_CHECK_EQ (legacyRestored.getPatternChainBars (0), 2);
    BP_CHECK_EQ (legacyRestored.getPatternChainBars (1), 2);
    BP_CHECK_EQ (legacyRestored.getPatternChainBars (2), 0);
    BP_CHECK_EQ (legacyRestored.getPatternChainBars (3), 0);
}
