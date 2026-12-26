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

BP_TEST (LiveRigStore_richMetadataRoundTripUpdateAndBackwardCompat)
{
    const auto root = makeRigTempRoot();
    LiveRigStore store (root);

    LiveRigDocument rig;
    rig.name = "Club Gig Rig";
    rig.color = "purple";
    rig.tags = "live, acoustic";
    rig.comments = "Peak-time opener";
    rig.favourite = true;

    auto* chainsObj = new juce::DynamicObject();
    chainsObj->setProperty ("chains", 1);
    rig.chainsState = juce::var (chainsObj);

    LiveScene verse;
    verse.name = "Verse Clean";
    verse.bpm = 118.0f;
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
    if (! list.empty())
    {
        BP_CHECK_EQ (list[0].color, juce::String ("purple"));
        BP_CHECK_EQ (list[0].tags, juce::String ("live, acoustic"));
        BP_CHECK_EQ (list[0].comments, juce::String ("Peak-time opener"));
        BP_CHECK (list[0].favourite);
        BP_CHECK (list[0].updatedAt.isNotEmpty());
    }

    LiveRigDocument loaded;
    BP_CHECK (store.loadRig (savedId, loaded, error));
    BP_CHECK_EQ (loaded.color, juce::String ("purple"));
    BP_CHECK_EQ (loaded.tags, juce::String ("live, acoustic"));
    BP_CHECK_EQ (loaded.comments, juce::String ("Peak-time opener"));
    BP_CHECK (loaded.favourite);
    BP_CHECK (loaded.updatedAt.isNotEmpty());
    BP_CHECK_EQ (static_cast<int> (loaded.chainsState.getProperty ("chains", 0)), 1);

    // --- updateRigMeta preserves scenes / stompboxes / chainsState ----------
    BP_CHECK (store.updateRigMeta (savedId, "Club Rig Renamed", "blue",
                                   "studio, revised", "Updated notes", false, error));

    LiveRigDocument afterMeta;
    BP_CHECK (store.loadRig (savedId, afterMeta, error));
    BP_CHECK_EQ (afterMeta.name, juce::String ("Club Rig Renamed"));
    BP_CHECK_EQ (afterMeta.color, juce::String ("blue"));
    BP_CHECK_EQ (afterMeta.tags, juce::String ("studio, revised"));
    BP_CHECK_EQ (afterMeta.comments, juce::String ("Updated notes"));
    BP_CHECK (! afterMeta.favourite);
    BP_CHECK (afterMeta.updatedAt.isNotEmpty());
    BP_CHECK_EQ (static_cast<int> (afterMeta.scenes.size()), 1);
    BP_CHECK_EQ (afterMeta.scenes[0].name, juce::String ("Verse Clean"));
    BP_CHECK_NEAR (afterMeta.scenes[0].bpm, 118.0f, 0.001f);
    BP_CHECK_EQ (static_cast<int> (afterMeta.stompboxes.size()), 1);
    BP_CHECK_EQ (afterMeta.stompboxes[0].label, juce::String ("Lead Delay"));
    BP_CHECK_EQ (static_cast<int> (afterMeta.chainsState.getProperty ("chains", 0)), 1);

    // Favourites sort first in listRigs.
    LiveRigDocument other;
    other.name = "Zzz Other Rig";
    other.favourite = true;
    juce::String otherId;
    BP_CHECK (store.saveRig (other, otherId, error));
    const auto sorted = store.listRigs();
    BP_CHECK_EQ (static_cast<int> (sorted.size()), 2);
    if (! sorted.empty())
    {
        BP_CHECK_EQ (sorted[0].id, otherId);
        BP_CHECK (sorted[0].favourite);
    }

    // updateRigMeta on a missing rig fails cleanly.
    juce::String metaError;
    BP_CHECK (! store.updateRigMeta ("no-such-rig", "Nope", "", "", "", false, metaError));
    BP_CHECK (metaError.isNotEmpty());

    // --- Backward-compatible loading of a pre-metadata v1 JSON file ---------
    const auto legacyFile = root.getChildFile ("legacy-rig.json");
    BP_CHECK (legacyFile.replaceWithText (
        "{\"version\":1,\"id\":\"legacy-rig\",\"name\":\"Legacy Rig\","
        "\"scenes\":[],\"stompboxes\":[]}"));

    LiveRigDocument legacy;
    BP_CHECK (store.loadRig ("legacy-rig", legacy, error));
    BP_CHECK_EQ (legacy.name, juce::String ("Legacy Rig"));
    BP_CHECK (legacy.color.isEmpty());
    BP_CHECK (legacy.tags.isEmpty());
    BP_CHECK (legacy.comments.isEmpty());
    BP_CHECK (! legacy.favourite);
    BP_CHECK (legacy.updatedAt.isNotEmpty()); // falls back to the file mtime

    bool foundLegacy = false;
    for (const auto& s : store.listRigs())
    {
        if (s.id == "legacy-rig")
        {
            foundLegacy = true;
            BP_CHECK (s.color.isEmpty());
            BP_CHECK (! s.favourite);
            BP_CHECK (s.updatedAt.isNotEmpty());
        }
    }
    BP_CHECK (foundLegacy);

    root.deleteRecursively();
}

BP_TEST (LiveRigStore_saveAsNewNeverClobbersExistingRig)
{
    const auto root = makeRigTempRoot();
    LiveRigStore store (root);
    juce::String error;

    LiveRigDocument first;
    first.name = "Club Gig Rig";
    first.comments = "First take";
    juce::String firstId;
    BP_CHECK (store.saveRig (first, firstId, error));
    BP_CHECK_EQ (firstId, juce::String ("club-gig-rig"));

    // A second new save with the same name gets a suffixed slug.
    LiveRigDocument second;
    second.name = "Club Gig Rig";
    second.comments = "Second take";
    juce::String secondId;
    BP_CHECK (store.saveRig (second, secondId, error));
    BP_CHECK_EQ (secondId, juce::String ("club-gig-rig-2"));

    LiveRigDocument third;
    third.name = "Club Gig Rig";
    third.comments = "Third take";
    juce::String thirdId;
    BP_CHECK (store.saveRig (third, thirdId, error));
    BP_CHECK_EQ (thirdId, juce::String ("club-gig-rig-3"));

    LiveRigDocument loadedFirst, loadedSecond, loadedThird;
    BP_CHECK (store.loadRig (firstId, loadedFirst, error));
    BP_CHECK (store.loadRig (secondId, loadedSecond, error));
    BP_CHECK (store.loadRig (thirdId, loadedThird, error));
    BP_CHECK_EQ (loadedFirst.comments, juce::String ("First take"));
    BP_CHECK_EQ (loadedSecond.comments, juce::String ("Second take"));
    BP_CHECK_EQ (loadedThird.comments, juce::String ("Third take"));
    BP_CHECK_EQ (static_cast<int> (store.listRigs().size()), 3);

    // An explicit id (Update Rig) overwrites its own file in place.
    LiveRigDocument update;
    update.id = firstId;
    update.name = "Club Gig Rig";
    update.comments = "First updated";
    juce::String updateId;
    BP_CHECK (store.saveRig (update, updateId, error));
    BP_CHECK_EQ (updateId, firstId);
    BP_CHECK_EQ (static_cast<int> (store.listRigs().size()), 3);

    LiveRigDocument loadedUpdated, loadedSecondAgain;
    BP_CHECK (store.loadRig (firstId, loadedUpdated, error));
    BP_CHECK (store.loadRig (secondId, loadedSecondAgain, error));
    BP_CHECK_EQ (loadedUpdated.comments, juce::String ("First updated"));
    BP_CHECK_EQ (loadedSecondAgain.comments, juce::String ("Second take"));

    root.deleteRecursively();
}
