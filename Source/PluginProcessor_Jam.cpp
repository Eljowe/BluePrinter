#include "PluginProcessor.h"

// =============================================================================
// Jam Mode (0073/0074)
// =============================================================================

juce::var BluePrinterAudioProcessor::getJamStateSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("running", jamRunning.load (std::memory_order_acquire));
    obj->setProperty ("activePattern", stepSequencer.getActivePattern());
    obj->setProperty ("queuedPattern", stepSequencer.getQueuedPattern());
    obj->setProperty ("currentStep", stepSequencer.getCurrentStep());
    obj->setProperty ("recordArmedLane", stepSequencer.getRecordArmedLane());
    obj->setProperty ("chainEnabled", stepSequencer.isPatternChainEnabled());
    {
        juce::Array<juce::var> chainBarsArr;
        for (int i = 0; i < StepSequencer::maxPatterns; ++i)
            chainBarsArr.add (stepSequencer.getPatternChainBars (i));
        obj->setProperty ("chainBars", juce::var (chainBarsArr));
    }
    obj->setProperty ("activeSetId", activeJamSetId);
    obj->setProperty ("activeSetName", activeJamSetName);
    obj->setProperty ("activeSetKey", activeJamSetKey);
    obj->setProperty ("activeSetColor", activeJamSetColor);
    obj->setProperty ("activeSetTags", activeJamSetTags);
    obj->setProperty ("activeSetComments", activeJamSetComments);
    obj->setProperty ("activeSetFavourite", activeJamSetFavourite);
    obj->setProperty ("sequencer", stepSequencer.toVar());
    obj->setProperty ("midiLearnAction", midiControllerMap.getLearnAction());
    obj->setProperty ("midiBindings", midiControllerMap.toVar());

    juce::Array<juce::var> loopsArr;
    const char* defaultLoopNames[MultiTrackLooper::maxLanes] = { "Bass", "Guitar", "Lead", "Texture" };
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
    {
        const auto st = jamLooper.getLaneStatus (i);
        auto* lObj = new juce::DynamicObject();
        lObj->setProperty ("index", i);
        lObj->setProperty ("name", defaultLoopNames[i]);
        lObj->setProperty ("state", static_cast<int> (st.state));
        lObj->setProperty ("lengthBars", st.lengthBars);
        lObj->setProperty ("lengthSamples", st.lengthSamples);
        lObj->setProperty ("muted", st.muted);
        lObj->setProperty ("queued", st.queuedAction);
        lObj->setProperty ("gainDb", static_cast<double> (st.gainDb));
        lObj->setProperty ("level", static_cast<double> (st.level));
        loopsArr.add (juce::var (lObj));
    }
    obj->setProperty ("loopLanes", juce::var (loopsArr));

    juce::Array<juce::var> setsArr;
    for (const auto& s : jamSetStore.listSets())
    {
        auto* sObj = new juce::DynamicObject();
        sObj->setProperty ("id", s.id);
        sObj->setProperty ("name", s.name);
        sObj->setProperty ("bpm", s.bpm);
        sObj->setProperty ("key", s.key);
        sObj->setProperty ("color", s.color);
        sObj->setProperty ("tags", s.tags);
        sObj->setProperty ("comments", s.comments);
        sObj->setProperty ("favourite", s.favourite);
        sObj->setProperty ("updatedAt", s.updatedAt);
        setsArr.add (juce::var (sObj));
    }
    obj->setProperty ("sets", juce::var (setsArr));

    // Compact chain list for Jam Mode instrument strips & sequencer target picker.
    juce::Array<juce::var> chainsArr;
    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            auto* cObj = new juce::DynamicObject();
            cObj->setProperty ("id", ch->getChainId());
            cObj->setProperty ("name", ch->getName());
            cObj->setProperty ("color", ch->getColor());
            cObj->setProperty ("muted", ch->isMuted());
            cObj->setProperty ("inputMuted", ch->isInputMuted());
            cObj->setProperty ("wantsMidi", ch->wantsMidiPass());
            cObj->setProperty ("volumeDb", static_cast<double> (ch->getVolumeDb()));
            chainsArr.add (juce::var (cObj));
        }
    }
    obj->setProperty ("chains", juce::var (chainsArr));

    return juce::var (obj);
}

void BluePrinterAudioProcessor::setJamRunning (bool enabled)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    if (enabled)
    {
        // Order matters: reset phase and sample pos BEFORE flipping jamRunning
        // so the very first audio block sees pos=0 and lastStepIndex=-1.
        stepSequencer.resetPhase();
        stepSequencer.setRunning (true);
        jamSamplePos.store (0, std::memory_order_release);
        jamRunning.store (true, std::memory_order_release);
        setMidiClockEnabled (true);
    }
    else
    {
        jamRunning.store (false, std::memory_order_release);
        stepSequencer.setRunning (false);
        setMidiClockEnabled (false);
    }
    listeners.call ([](Listener& l)
    {
        l.transportChanged();
        l.jamStateChanged();
    });
}

void BluePrinterAudioProcessor::jamQueuePattern (int patternIndex)
{
    stepSequencer.queuePattern (patternIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPatternChainEnabled (bool enabled)
{
    jamSetPatternChain (true, enabled, -1, 0);
}

void BluePrinterAudioProcessor::jamSetPatternChainBars (int patternIndex, int bars)
{
    jamSetPatternChain (false, false, patternIndex, bars);
}

void BluePrinterAudioProcessor::jamSetPatternChain (bool hasEnabled, bool enabled,
                                                    int patternIndex, int bars)
{
    if (hasEnabled)
        stepSequencer.setPatternChainEnabled (enabled);
    if (patternIndex >= 0)
        stepSequencer.setPatternChainBars (patternIndex, bars);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPatternChain (
    bool enabled, const std::array<int, StepSequencer::maxPatterns>& bars)
{
    stepSequencer.setPatternChainEnabled (enabled);
    for (int i = 0; i < StepSequencer::maxPatterns; ++i)
        stepSequencer.setPatternChainBars (i, bars[static_cast<size_t> (i)]);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamToggleStep (int laneIndex, int patternIndex, int stepIndex)
{
    stepSequencer.toggleStep (laneIndex, patternIndex, stepIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetStep (int laneIndex, int patternIndex, int stepIndex,
                                            bool active, int note, int velocity, bool accent, float gate)
{
    StepSequencer::Step st;
    st.active = active;
    st.note = note;
    st.velocity = velocity;
    st.accent = accent;
    st.gateFraction = gate;
    stepSequencer.setStep (laneIndex, patternIndex, stepIndex, st);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPatternLength (int laneIndex, int patternIndex, int lengthSteps)
{
    stepSequencer.setPatternLength (laneIndex, patternIndex, lengthSteps);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamClearPattern (int laneIndex, int patternIndex)
{
    stepSequencer.clearPattern (laneIndex, patternIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamGeneratePattern (int laneIndex, int patternIndex,
                                                    const juce::String& kind, int note, int pulses)
{
    if (kind == "fourOnFloor")
        stepSequencer.fillFourOnFloor (laneIndex, patternIndex, note);
    else if (kind == "offbeatHats")
        stepSequencer.fillOffbeatHats (laneIndex, patternIndex, note);
    else if (kind == "rollingBass")
        stepSequencer.fillRollingBass (laneIndex, patternIndex, note >= 0 ? note : 36);
    else if (kind == "euclidean")
        stepSequencer.fillEuclidean (laneIndex, patternIndex, pulses > 0 ? pulses : 5, 16, 0, note);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetLaneConfig (int laneIndex, const juce::String& name,
                                                  const juce::String& mode, const juce::String& targetKind,
                                                  const juce::String& targetChainId, int midiChannel, int defaultNote)
{
    stepSequencer.setLaneConfig (
        laneIndex, name,
        mode == "melodic" ? StepSequencer::LaneMode::Melodic : StepSequencer::LaneMode::Drum,
        targetKind == "midiOut" ? StepSequencer::TargetKind::MidiOut : StepSequencer::TargetKind::Chain,
        targetChainId, midiChannel, defaultNote);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetLaneMuted (int laneIndex, bool muted)
{
    stepSequencer.setLaneMuted (laneIndex, muted);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamPreviewNote (int laneIndex, int note, int velocity)
{
    const auto lane = stepSequencer.getLaneCopy (laneIndex);
    if (lane.targetKind == StepSequencer::TargetKind::MidiOut && ! midiClockOutput.isOpen())
        midiClockOutput.open();
    stepSequencer.triggerPreviewNote (laneIndex, note, velocity);
}

void BluePrinterAudioProcessor::jamAddLane (int cloneFromLane)
{
    if (stepSequencer.addLane (cloneFromLane) >= 0)
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamRemoveLane (int laneIndex)
{
    if (stepSequencer.removeLane (laneIndex))
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamTogglePolyNote (int laneIndex, int patternIndex, int stepIndex,
                                                   int note, int lengthSteps, int velocity)
{
    const bool added = stepSequencer.togglePolyNote (laneIndex, patternIndex, stepIndex,
                                                     note, lengthSteps, velocity);
    if (added)
        jamPreviewNote (laneIndex, note, velocity);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPolyNote (int laneIndex, int patternIndex, int stepIndex,
                                                int note, int lengthSteps, int velocity)
{
    if (stepSequencer.setPolyNote (laneIndex, patternIndex, stepIndex,
                                   note, lengthSteps, velocity))
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamTransposePattern (int laneIndex, int patternIndex, int semitones)
{
    stepSequencer.transposePattern (laneIndex, patternIndex, semitones);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamCopyBar (int laneIndex, int patternIndex, int srcBar, int dstBar)
{
    stepSequencer.copyBar (laneIndex, patternIndex, srcBar, dstBar);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetRecordLane (int laneIndex)
{
    stepSequencer.setRecordArmedLane (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopRecord (int laneIndex)
{
    jamLooper.triggerLaneRecord (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopPlayToggle (int laneIndex)
{
    jamLooper.triggerLanePlayToggle (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetBars (int laneIndex, int bars)
{
    jamLooper.setLaneLengthBars (laneIndex, bars);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetMuted (int laneIndex, bool muted)
{
    jamLooper.setLaneMuted (laneIndex, muted);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetGainDb (int laneIndex, float db)
{
    jamLooper.setLaneGainDb (laneIndex, db);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopClear (int laneIndex)
{
    jamLooper.clearLane (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

bool BluePrinterAudioProcessor::saveJamSet (const juce::String& name, const juce::String& existingId,
                                            const juce::String& key, const juce::String& color,
                                            const juce::String& tags, const juce::String& comments,
                                            bool favourite,
                                            juce::String& outId, juce::String& outError)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    JamSetDocument doc;
    doc.id = existingId;
    doc.name = name;
    doc.bpm = static_cast<double> (bpm.load (std::memory_order_acquire));
    doc.key = key;
    doc.color = color;
    doc.tags = tags;
    doc.comments = comments;
    doc.favourite = favourite;
    doc.sequencerState = stepSequencer.toVar();
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
        doc.loopLaneBars[static_cast<size_t> (i)] = jamLooper.getLaneStatus (i).lengthBars;

    if (! jamSetStore.saveSet (doc, outId, outError))
        return false;

    activeJamSetId = outId;
    activeJamSetName = doc.name.trim().isNotEmpty() ? doc.name.trim() : outId;
    activeJamSetKey = key;
    activeJamSetColor = color;
    activeJamSetTags = tags;
    activeJamSetComments = comments;
    activeJamSetFavourite = favourite;
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::updateJamSetMeta (const juce::String& id, const juce::String& name,
                                                  const juce::String& key, const juce::String& color,
                                                  const juce::String& tags, const juce::String& comments,
                                                  bool favourite, juce::String& outError)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    if (! jamSetStore.updateSetMeta (id, name, key, color, tags, comments, favourite, outError))
        return false;

    if (activeJamSetId.isNotEmpty() && JamSetStore::sanitiseId (id) == JamSetStore::sanitiseId (activeJamSetId))
    {
        if (name.trim().isNotEmpty())
            activeJamSetName = name.trim().substring (0, 64);
        activeJamSetKey = key;
        activeJamSetColor = color;
        activeJamSetTags = tags;
        activeJamSetComments = comments;
        activeJamSetFavourite = favourite;
    }
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::loadJamSet (const juce::String& id, juce::String& outError)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    JamSetDocument doc;
    if (! jamSetStore.loadSet (id, doc, outError))
        return false;

    setBpm (static_cast<float> (doc.bpm));
    stepSequencer.fromVar (doc.sequencerState);
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
        jamLooper.setLaneLengthBars (i, doc.loopLaneBars[static_cast<size_t> (i)]);

    activeJamSetId = doc.id;
    activeJamSetName = doc.name;
    activeJamSetKey = doc.key;
    activeJamSetColor = doc.color;
    activeJamSetTags = doc.tags;
    activeJamSetComments = doc.comments;
    activeJamSetFavourite = doc.favourite;
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteJamSet (const juce::String& id)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    if (! jamSetStore.deleteSet (id))
        return false;
    if (activeJamSetId == id)
    {
        activeJamSetId.clear();
        activeJamSetName.clear();
        activeJamSetKey.clear();
        activeJamSetColor.clear();
        activeJamSetTags.clear();
        activeJamSetComments.clear();
        activeJamSetFavourite = false;
    }
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::bounceJamToLibrary (const juce::String& name, juce::String& outError)
{
    juce::AudioBuffer<float> mix;
    if (! jamLooper.bounceMixTo (mix))
    {
        outError = "No active jam loops to bounce. Record at least one loop lane first.";
        return false;
    }

    const juce::String title = name.trim().isNotEmpty()
        ? name.trim().substring (0, 64)
        : (activeJamSetName.isNotEmpty() ? (activeJamSetName + " bounce") : "Jam Bounce");

    auto snippet = library.addSnippet (
        std::make_shared<juce::AudioBuffer<float>> (std::move (mix)),
        currentSampleRate, title);
    if (snippet == nullptr)
    {
        outError = "Could not add jam bounce to library.";
        return false;
    }

    if (libraryFolder.isDirectory())
    {
        juce::String savedPath, saveErr;
        if (library.saveSnippetToFolder (*snippet, libraryFolder, savedPath, saveErr))
            library.markSaved (snippet->id, savedPath);
    }

    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}
