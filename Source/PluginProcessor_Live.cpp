#include "PluginProcessor.h"

//==============================================================================
// Stage Mode & Live Rigs (0070 / 0071)

bool BluePrinterAudioProcessor::isStompboxActive (const LiveStompbox& stomp) const
{
    auto* chain = getChainById (stomp.chainId);
    if (chain == nullptr)
        return false;
    if (stomp.target == "chainMute")
        return ! chain->isMuted();
    if (stomp.target == "slotBypass")
    {
        if (stomp.slotIndex < 0 || stomp.slotIndex >= chain->getNumPlugins())
            return false;
        return ! chain->isSlotBypassed (stomp.slotIndex);
    }
    // Default "chainInput": active when input is NOT muted (trails/spillover).
    return ! chain->isInputMuted();
}

juce::var BluePrinterAudioProcessor::getLiveStateSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("activeRigId", activeRigId);
    obj->setProperty ("activeRigName", activeRigName);
    obj->setProperty ("activeRigColor", activeLiveRigColor);
    obj->setProperty ("activeRigTags", activeLiveRigTags);
    obj->setProperty ("activeRigComments", activeLiveRigComments);
    obj->setProperty ("activeRigFavourite", activeLiveRigFavourite);
    obj->setProperty ("activeSceneIndex", activeSceneIndex);
    obj->setProperty ("activeSongIndex", activeLiveSongIndex);
    obj->setProperty ("midiLearnAction", midiControllerMap.getLearnAction());
    obj->setProperty ("midiBindings", midiControllerMap.toVar());

    juce::Array<juce::var> scenesArr;
    for (const auto& s : liveScenes)
        scenesArr.add (LiveRigStore::sceneToVar (s));
    obj->setProperty ("scenes", juce::var (scenesArr));

    juce::Array<juce::var> stompsArr;
    for (const auto& st : liveStompboxes)
    {
        auto v = LiveRigStore::stompboxToVar (st);
        if (auto* stObj = v.getDynamicObject())
            stObj->setProperty ("active", isStompboxActive (st));
        stompsArr.add (v);
    }
    obj->setProperty ("stompboxes", juce::var (stompsArr));

    juce::Array<juce::var> rigsArr;
    for (const auto& r : liveRigStore.listRigs())
    {
        auto* rObj = new juce::DynamicObject();
        rObj->setProperty ("id", r.id);
        rObj->setProperty ("name", r.name);
        rObj->setProperty ("sceneCount", r.sceneCount);
        rObj->setProperty ("stompboxCount", r.stompboxCount);
        rObj->setProperty ("color", r.color);
        rObj->setProperty ("tags", r.tags);
        rObj->setProperty ("comments", r.comments);
        rObj->setProperty ("favourite", r.favourite);
        rObj->setProperty ("updatedAt", r.updatedAt);
        rigsArr.add (juce::var (rObj));
    }
    obj->setProperty ("rigs", juce::var (rigsArr));

    // Compact chain summary for Stage Mode Edit pickers & live trails status.
    juce::Array<juce::var> chainsArr;
    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            auto* cObj = new juce::DynamicObject();
            cObj->setProperty ("id", ch->getChainId());
            cObj->setProperty ("name", ch->getName());
            cObj->setProperty ("color", ch->getColor());
            cObj->setProperty ("inputMuted", ch->isInputMuted());
            cObj->setProperty ("muted", ch->isMuted());
            cObj->setProperty ("wantsMidi", ch->wantsMidiPass());
            cObj->setProperty ("volumeDb", static_cast<double> (ch->getVolumeDb()));
            juce::Array<juce::var> slotArr;
            const int numSlots = ch->getNumPlugins();
            for (int i = 0; i < numSlots; ++i)
            {
                auto* sObj = new juce::DynamicObject();
                sObj->setProperty ("name", ch->getSlotName (i));
                sObj->setProperty ("bypassed", ch->isSlotBypassed (i));
                slotArr.add (juce::var (sObj));
            }
            cObj->setProperty ("slots", juce::var (slotArr));
            chainsArr.add (juce::var (cObj));
        }
    }
    obj->setProperty ("chains", juce::var (chainsArr));

    return juce::var (obj);
}

bool BluePrinterAudioProcessor::selectLiveScene (int index)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;

    const auto& scene = liveScenes[static_cast<size_t> (index)];
    activeSceneIndex = index;

    for (const auto& ov : scene.chains)
    {
        auto* chain = getChainById (ov.chainId);
        if (chain == nullptr)
            continue;
        chain->setInputMuted (ov.inputMuted);
        chain->setMuted (ov.hardMuted);
        chain->setVolumeDb (ov.volumeDb);
        // setWantsMidi(false) automatically queues All-Notes-Off on disarm.
        chain->setWantsMidi (ov.wantsMidi);
        const int count = juce::jmin (chain->getNumPlugins(),
                                      static_cast<int> (ov.slotBypasses.size()));
        for (int i = 0; i < count; ++i)
        {
            const bool wantBypass = ov.slotBypasses[static_cast<size_t> (i)];
            if (chain->isSlotBypassed (i) != wantBypass)
                chain->setBypass (i, wantBypass);
        }
    }

    if (scene.bpm > 0.0f)
        setBpm (scene.bpm);

    // Send outbound Program Change to drum machine before Start so hardware
    // launches the new pattern on beat 1.
    if (scene.drumPcProgram >= 0)
    {
        if (! midiClockOutput.isOpen())
            midiClockOutput.open();
        midiClockOutput.sendProgramChange (scene.drumPcChannel, scene.drumPcProgram);
    }

    if (scene.clockAction == "start")
        setMidiClockEnabled (true);
    else if (scene.clockAction == "stop")
        setMidiClockEnabled (false);

    listeners.call ([](Listener& l)
    {
        l.pluginChainChanged();
        l.transportChanged();
        l.liveStateChanged();
    });
    return true;
}

bool BluePrinterAudioProcessor::captureLiveScene (int index, const juce::String& name,
                                                  float sceneBpm, const juce::String& clockAction,
                                                  int drumPcChannel, int drumPcProgram)
{
    if (index < 0 || index >= LiveRigDocument::maxScenes)
        return false;

    if (index >= static_cast<int> (liveScenes.size()))
        liveScenes.resize (static_cast<size_t> (index + 1));

    LiveScene scene;
    scene.name = name.trim().isNotEmpty() ? name.trim().substring (0, 40)
                                          : ("Scene " + juce::String (index + 1));
    scene.bpm = (sceneBpm > 0.0f) ? juce::jlimit (20.0f, 300.0f, sceneBpm) : 0.0f;
    scene.clockAction = (clockAction == "start" || clockAction == "stop")
        ? clockAction : juce::String ("keep");
    scene.drumPcChannel = juce::jlimit (1, 16, drumPcChannel);
    scene.drumPcProgram = (drumPcProgram >= 0) ? juce::jlimit (0, 127, drumPcProgram) : -1;

    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            LiveChainOverride ov;
            ov.chainId = ch->getChainId();
            ov.inputMuted = ch->isInputMuted();
            ov.hardMuted = ch->isMuted();
            ov.volumeDb = ch->getVolumeDb();
            ov.wantsMidi = ch->wantsMidiPass();
            const int numSlots = ch->getNumPlugins();
            for (int i = 0; i < numSlots; ++i)
                ov.slotBypasses.push_back (ch->isSlotBypassed (i));
            scene.chains.push_back (std::move (ov));
        }
    }

    liveScenes[static_cast<size_t> (index)] = std::move (scene);
    activeSceneIndex = index;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::updateLiveSceneMeta (int index, const juce::String& name,
                                                     float sceneBpm, const juce::String& clockAction,
                                                     int drumPcChannel, int drumPcProgram)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;

    auto& scene = liveScenes[static_cast<size_t> (index)];
    if (name.trim().isNotEmpty())
        scene.name = name.trim().substring (0, 40);
    scene.bpm = (sceneBpm > 0.0f) ? juce::jlimit (20.0f, 300.0f, sceneBpm) : 0.0f;
    scene.clockAction = (clockAction == "start" || clockAction == "stop")
        ? clockAction : juce::String ("keep");
    scene.drumPcChannel = juce::jlimit (1, 16, drumPcChannel);
    scene.drumPcProgram = (drumPcProgram >= 0) ? juce::jlimit (0, 127, drumPcProgram) : -1;

    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteLiveScene (int index)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;
    liveScenes.erase (liveScenes.begin() + index);
    if (activeSceneIndex == index)
        activeSceneIndex = -1;
    else if (activeSceneIndex > index)
        --activeSceneIndex;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::toggleLiveStompbox (int index)
{
    if (index < 0 || index >= static_cast<int> (liveStompboxes.size()))
        return false;

    const auto& stomp = liveStompboxes[static_cast<size_t> (index)];
    auto* chain = getChainById (stomp.chainId);
    if (chain == nullptr)
        return false;

    if (stomp.target == "chainMute")
    {
        chain->setMuted (! chain->isMuted());
    }
    else if (stomp.target == "slotBypass")
    {
        if (stomp.slotIndex < 0 || stomp.slotIndex >= chain->getNumPlugins())
            return false;
        chain->setBypass (stomp.slotIndex, ! chain->isSlotBypassed (stomp.slotIndex));
    }
    else
    {
        chain->setInputMuted (! chain->isInputMuted());
    }

    listeners.call ([](Listener& l)
    {
        l.pluginChainChanged();
        l.liveStateChanged();
    });
    return true;
}

bool BluePrinterAudioProcessor::setLiveStompbox (int index, const juce::String& label,
                                                 const juce::String& target,
                                                 const juce::String& chainId, int slotIndex)
{
    if (index < 0 || index >= LiveRigDocument::maxStompboxes)
        return false;
    if (index >= static_cast<int> (liveStompboxes.size()))
        liveStompboxes.resize (static_cast<size_t> (index + 1));

    LiveStompbox st;
    st.label = label.trim().isNotEmpty() ? label.trim().substring (0, 32)
                                         : ("Stomp " + juce::String (index + 1));
    st.target = (target == "chainMute" || target == "slotBypass") ? target : juce::String ("chainInput");
    st.chainId = chainId.trim().substring (0, 32);
    st.slotIndex = juce::jmax (0, slotIndex);
    liveStompboxes[static_cast<size_t> (index)] = std::move (st);

    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::clearLiveStompbox (int index)
{
    if (index < 0 || index >= static_cast<int> (liveStompboxes.size()))
        return false;
    liveStompboxes.erase (liveStompboxes.begin() + index);
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::saveLiveRig (const juce::String& name, const juce::String& existingId,
                                             juce::String& outId, juce::String& outError,
                                             const juce::String& color,
                                             const juce::String& tags,
                                             const juce::String& comments,
                                             bool favourite)
{
    LiveRigDocument doc;
    doc.id = existingId;
    doc.name = name;
    doc.chainsState = chainStatePersistence->makeState();
    doc.scenes = liveScenes;
    doc.stompboxes = liveStompboxes;
    doc.color = color;
    doc.tags = tags;
    doc.comments = comments;
    doc.favourite = favourite;

    if (! liveRigStore.saveRig (doc, outId, outError))
        return false;

    activeRigId = outId;
    activeRigName = doc.name.trim().isNotEmpty() ? doc.name.trim() : outId;
    activeLiveRigColor = color;
    activeLiveRigTags = tags;
    activeLiveRigComments = comments;
    activeLiveRigFavourite = favourite;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::updateLiveRigMeta (const juce::String& id, const juce::String& name,
                                                   const juce::String& color, const juce::String& tags,
                                                   const juce::String& comments, bool favourite,
                                                   juce::String& outError)
{
    if (! liveRigStore.updateRigMeta (id, name, color, tags, comments, favourite, outError))
        return false;

    if (activeRigId.isNotEmpty() && LiveRigStore::sanitiseId (id) == LiveRigStore::sanitiseId (activeRigId))
    {
        if (name.trim().isNotEmpty())
            activeRigName = name.trim().substring (0, 80);
        activeLiveRigColor = color;
        activeLiveRigTags = tags;
        activeLiveRigComments = comments;
        activeLiveRigFavourite = favourite;
    }
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::loadLiveRig (const juce::String& id, juce::String& outError)
{
    LiveRigDocument doc;
    if (! liveRigStore.loadRig (id, doc, outError))
        return false;

    if (! doc.chainsState.isVoid())
        applyChainState (doc.chainsState, outError);

    activeRigId = doc.id;
    activeRigName = doc.name;
    activeLiveRigColor = doc.color;
    activeLiveRigTags = doc.tags;
    activeLiveRigComments = doc.comments;
    activeLiveRigFavourite = doc.favourite;
    liveScenes = std::move (doc.scenes);
    liveStompboxes = std::move (doc.stompboxes);
    activeSceneIndex = liveScenes.empty() ? -1 : 0;
    persistLiveSessionBoard();

    if (activeSceneIndex == 0)
        selectLiveScene (0);
    else
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteLiveRig (const juce::String& id)
{
    const bool ok = liveRigStore.deleteRig (id);
    if (ok && activeRigId == id)
    {
        activeRigId.clear();
        activeRigName.clear();
        activeLiveRigColor.clear();
        activeLiveRigTags.clear();
        activeLiveRigComments.clear();
        activeLiveRigFavourite = false;
        persistLiveSessionBoard();
    }
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return ok;
}

void BluePrinterAudioProcessor::startMidiLearn (const juce::String& action)
{
    midiControllerMap.startLearn (action);
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::cancelMidiLearn()
{
    midiControllerMap.cancelLearn();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::clearMidiBinding (const juce::String& action)
{
    if (midiControllerMap.clearBinding (action))
    {
        persistLiveMidiBindings();
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
    }
}

void BluePrinterAudioProcessor::setActiveLiveSongIndex (int index)
{
    const auto& allSongs = songs.all();
    if (allSongs.empty() || index < 0 || index >= static_cast<int> (allSongs.size()))
    {
        activeLiveSongIndex = -1;
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
        return;
    }

    activeLiveSongIndex = index;
    const auto& song = allSongs[static_cast<size_t> (index)];
    setBpm (song.bpm);
    setTimeSignature (song.numerator, song.denominator);

    if (song.liveRigId.isNotEmpty() && song.liveRigId != activeRigId)
    {
        juce::String err;
        loadLiveRig (song.liveRigId, err);
    }
    if (song.defaultSceneIndex >= 0 && song.defaultSceneIndex < static_cast<int> (liveScenes.size()))
        selectLiveScene (song.defaultSceneIndex);
    else
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::navigateLive (const juce::String& target, int delta)
{
    if (delta == 0)
        return;

    if (target == "scene")
    {
        const int count = static_cast<int> (liveScenes.size());
        if (count <= 0)
            return;
        int next = activeSceneIndex < 0 ? 0 : (activeSceneIndex + delta) % count;
        if (next < 0)
            next += count;
        selectLiveScene (next);
    }
    else if (target == "song")
    {
        const int count = static_cast<int> (songs.all().size());
        if (count > 0)
        {
            int next = activeLiveSongIndex < 0 ? 0 : (activeLiveSongIndex + delta) % count;
            if (next < 0)
                next += count;
            setActiveLiveSongIndex (next);
            return;
        }
        // Fallback when no songs exist: step through saved Rigs.
        const auto rigs = liveRigStore.listRigs();
        if (rigs.empty())
            return;
        int cur = -1;
        for (size_t i = 0; i < rigs.size(); ++i)
            if (rigs[i].id == activeRigId)
                cur = static_cast<int> (i);
        int next = cur < 0 ? 0 : (cur + delta) % static_cast<int> (rigs.size());
        if (next < 0)
            next += static_cast<int> (rigs.size());
        juce::String err;
        loadLiveRig (rigs[static_cast<size_t> (next)].id, err);
    }
}

void BluePrinterAudioProcessor::handleLiveMidiAction (const juce::String& action)
{
    if (action == "scene:prev")
        navigateLive ("scene", -1);
    else if (action == "scene:next")
        navigateLive ("scene", 1);
    else if (action == "song:prev")
        navigateLive ("song", -1);
    else if (action == "song:next")
        navigateLive ("song", 1);
    else if (action.startsWith ("scene:"))
        selectLiveScene (action.fromFirstOccurrenceOf ("scene:", false, false).getIntValue());
    else if (action.startsWith ("stomp:"))
        toggleLiveStompbox (action.fromFirstOccurrenceOf ("stomp:", false, false).getIntValue());
    else if (action == "jam:clock")
        setJamRunning (! isJamRunning());
    else if (action.startsWith ("jam:pattern:"))
        jamQueuePattern (action.fromFirstOccurrenceOf ("jam:pattern:", false, false).getIntValue());
    else if (action.startsWith ("jam:loop:"))
        jamLoopRecord (action.fromFirstOccurrenceOf ("jam:loop:", false, false).getIntValue());
    else if (action.startsWith ("jam:loopMute:"))
    {
        const int idx = action.fromFirstOccurrenceOf ("jam:loopMute:", false, false).getIntValue();
        jamLoopSetMuted (idx, ! jamLooper.getLaneStatus (idx).muted);
    }
    else if (action.startsWith ("jam:chainMute:"))
    {
        const auto cid = action.fromFirstOccurrenceOf ("jam:chainMute:", false, false);
        if (auto* ch = getChainById (cid))
            setChainMute (cid, ! ch->isMuted());
    }
}

void BluePrinterAudioProcessor::persistLiveMidiBindings()
{
    if (auto* props = getUserState())
    {
        props->setValue ("liveMidiBindings", midiControllerMap.toJson());
        props->saveIfNeeded();
    }
}

void BluePrinterAudioProcessor::persistLiveSessionBoard()
{
    if (auto* props = getUserState())
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("activeRigId", activeRigId);
        obj->setProperty ("activeRigName", activeRigName);
        obj->setProperty ("activeRigColor", activeLiveRigColor);
        obj->setProperty ("activeRigTags", activeLiveRigTags);
        obj->setProperty ("activeRigComments", activeLiveRigComments);
        obj->setProperty ("activeRigFavourite", activeLiveRigFavourite);
        juce::Array<juce::var> sArr;
        for (const auto& s : liveScenes)
            sArr.add (LiveRigStore::sceneToVar (s));
        obj->setProperty ("scenes", juce::var (sArr));
        juce::Array<juce::var> stArr;
        for (const auto& st : liveStompboxes)
            stArr.add (LiveRigStore::stompboxToVar (st));
        obj->setProperty ("stompboxes", juce::var (stArr));
        props->setValue ("liveSessionBoard", juce::JSON::toString (juce::var (obj), false));
        props->saveIfNeeded();
    }
}
