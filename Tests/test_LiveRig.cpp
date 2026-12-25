#include "TestRunner.h"
#include "LiveRig.h"

namespace
{
juce::File makeRigTempRoot()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                   .getChildFile ("bp-live-rig-test-" + juce::Uuid().toString());
    dir.createDirectory();
    return dir;
}
} // namespace

BP_TEST (LiveRigStore_savesLoadsListsAndDeletesCleanly)
{
    const auto root = makeRigTempRoot();
    LiveRigStore store (root);

    LiveRigDocument rig;
    rig.name = "Club Gig Rig";

    LiveScene verse;
    verse.name = "Verse Clean";
    verse.bpm = 118.0f;
    verse.clockAction = "start";
    verse.drumPcChannel = 10;
    verse.drumPcProgram = 4;
    LiveChainOverride gtr;
    gtr.chainId = "chain0";
    gtr.inputMuted = false;
    gtr.hardMuted = false;
    gtr.volumeDb = 0.0f;
    gtr.wantsMidi = false;
    gtr.slotBypasses = { false, true };
    verse.chains.push_back (gtr);
    rig.scenes.push_back (verse);

    LiveStompbox delay;
    delay.label = "Lead Delay";
    delay.target = "slotBypass";
    delay.chainId = "chain0";
    delay.slotIndex = 1;
    rig.stompboxes.push_back (delay);

    juce::String savedId, error;
    BP_CHECK (store.saveRig (rig, savedId, error));
    BP_CHECK_EQ (savedId, juce::String ("club-gig-rig"));

    const auto list = store.listRigs();
    BP_CHECK_EQ (static_cast<int> (list.size()), 1);
    BP_CHECK_EQ (list[0].name, juce::String ("Club Gig Rig"));
    BP_CHECK_EQ (list[0].sceneCount, 1);
    BP_CHECK_EQ (list[0].stompboxCount, 1);

    LiveRigDocument loaded;
    BP_CHECK (store.loadRig (savedId, loaded, error));
    BP_CHECK_EQ (loaded.name, juce::String ("Club Gig Rig"));
    BP_CHECK_EQ (static_cast<int> (loaded.scenes.size()), 1);
    BP_CHECK_NEAR (loaded.scenes[0].bpm, 118.0f, 0.001f);
    BP_CHECK_EQ (loaded.scenes[0].clockAction, juce::String ("start"));
    BP_CHECK_EQ (loaded.scenes[0].drumPcChannel, 10);
    BP_CHECK_EQ (loaded.scenes[0].drumPcProgram, 4);
    BP_CHECK_EQ (static_cast<int> (loaded.scenes[0].chains.size()), 1);
    BP_CHECK_EQ (static_cast<int> (loaded.scenes[0].chains[0].slotBypasses.size()), 2);
    BP_CHECK (loaded.scenes[0].chains[0].slotBypasses[1]);
    BP_CHECK_EQ (static_cast<int> (loaded.stompboxes.size()), 1);
    BP_CHECK_EQ (loaded.stompboxes[0].label, juce::String ("Lead Delay"));

    BP_CHECK (store.deleteRig (savedId));
    BP_CHECK_EQ (static_cast<int> (store.listRigs().size()), 0);

    root.deleteRecursively();
}

BP_TEST (LiveRigStore_rejectsUnsafeIdsAndClampsValues)
{
    const auto root = makeRigTempRoot();
    LiveRigStore store (root);

    BP_CHECK (store.resolveRigFile ("") == juce::File());
    BP_CHECK (store.resolveRigFile ("../../escape") != root.getParentDirectory().getChildFile ("escape.json"));

    LiveRigDocument doc;
    doc.name = "  ";
    LiveScene s;
    s.bpm = 999.0f;
    s.clockAction = "bogus";
    s.drumPcChannel = 99;
    s.drumPcProgram = 200;
    doc.scenes.push_back (s);

    const auto clean = LiveRigStore::sanitise (doc);
    BP_CHECK_EQ (clean.name, juce::String ("Untitled Rig"));
    BP_CHECK_NEAR (clean.scenes[0].bpm, 300.0f, 0.001f);
    BP_CHECK_EQ (clean.scenes[0].clockAction, juce::String ("keep"));
    BP_CHECK_EQ (clean.scenes[0].drumPcChannel, 16);
    BP_CHECK_EQ (clean.scenes[0].drumPcProgram, 127);

    root.deleteRecursively();
}
