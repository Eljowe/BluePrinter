#include "StepSequencer.h"

#include <algorithm>
#include <cmath>

namespace
{
int clampLengthSteps (int len)
{
    if (len <= 16) return 16;
    if (len <= 32) return 32;
    if (len <= 48) return 48;
    return StepSequencer::maxSteps;
}
} // namespace

StepSequencer::StepSequencer()
{
    initDefaults();
    audioSnapshot = live;
    audioSnapshotVersion = editVersion.load (std::memory_order_acquire);
}

void StepSequencer::initDefaults()
{
    const char* defaultNames[maxLanes] = { "Kick", "Hat", "Perc", "Bass" };
    const int   defaultNotes[maxLanes] = { 36, 42, 39, 36 };
    const LaneMode defaultModes[maxLanes] = {
        LaneMode::Drum, LaneMode::Drum, LaneMode::Drum, LaneMode::Melodic
    };

    for (int i = 0; i < maxLanes; ++i)
    {
        auto& lane = live.lanes[static_cast<size_t> (i)];
        lane.name = defaultNames[i];
        lane.mode = defaultModes[i];
        lane.targetKind = TargetKind::Chain;
        lane.targetChainId = "chain0";
        lane.midiChannel = i + 1;
        lane.defaultNote = defaultNotes[i];
        lane.muted = false;
        for (auto& pat : lane.patterns)
        {
            pat.lengthSteps = 16;
            for (auto& st : pat.steps)
            {
                st = {};
                st.note = defaultNotes[i];
            }
        }
    }
}

void StepSequencer::setRunning (bool shouldRun)
{
    running.store (shouldRun, std::memory_order_release);
}

void StepSequencer::resetPhase()
{
    lastStepIndex = -1;
    currentStep.store (0, std::memory_order_release);
}

void StepSequencer::selectPatternImmediate (int patternIndex)
{
    const int clamped = juce::jlimit (0, maxPatterns - 1, patternIndex);
    activePattern.store (clamped, std::memory_order_release);
    queuedPattern.store (-1, std::memory_order_release);
}

void StepSequencer::queuePattern (int patternIndex)
{
    const int clamped = juce::jlimit (0, maxPatterns - 1, patternIndex);
    if (! running.load (std::memory_order_acquire))
    {
        selectPatternImmediate (clamped);
        return;
    }
    if (clamped == activePattern.load (std::memory_order_acquire))
    {
        queuedPattern.store (-1, std::memory_order_release);
        return;
    }
    queuedPattern.store (clamped, std::memory_order_release);
}

void StepSequencer::setLaneConfig (int laneIndex,
                                   const juce::String& name,
                                   LaneMode mode,
                                   TargetKind targetKind,
                                   const juce::String& targetChainId,
                                   int midiChannel,
                                   int defaultNote)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    if (name.trim().isNotEmpty())
        lane.name = name.trim().substring (0, 32);
    lane.mode = mode;
    lane.targetKind = targetKind;
    lane.targetChainId = targetChainId.trim().substring (0, 32);
    lane.midiChannel = juce::jlimit (1, 16, midiChannel);
    lane.defaultNote = juce::jlimit (0, 127, defaultNote);
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::setLaneMuted (int laneIndex, bool muted)
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return;
    const juce::ScopedLock sl (lock);
    live.lanes[static_cast<size_t> (laneIndex)].muted = muted;
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::setPatternLength (int laneIndex, int patternIndex, int lengthSteps)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;
    const juce::ScopedLock sl (lock);
    live.lanes[static_cast<size_t> (laneIndex)]
        .patterns[static_cast<size_t> (patternIndex)]
        .lengthSteps = clampLengthSteps (lengthSteps);
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::setStep (int laneIndex, int patternIndex, int stepIndex, const Step& step)
{
    if (laneIndex < 0 || laneIndex >= maxLanes
        || patternIndex < 0 || patternIndex >= maxPatterns
        || stepIndex < 0 || stepIndex >= maxSteps)
        return;

    const juce::ScopedLock sl (lock);
    Step clean = step;
    clean.note = juce::jlimit (0, 127, clean.note);
    clean.velocity = juce::jlimit (1, 127, clean.velocity);
    clean.gateFraction = juce::jlimit (0.1f, 0.95f, clean.gateFraction);
    live.lanes[static_cast<size_t> (laneIndex)]
        .patterns[static_cast<size_t> (patternIndex)]
        .steps[static_cast<size_t> (stepIndex)] = clean;
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::toggleStep (int laneIndex, int patternIndex, int stepIndex)
{
    if (laneIndex < 0 || laneIndex >= maxLanes
        || patternIndex < 0 || patternIndex >= maxPatterns
        || stepIndex < 0 || stepIndex >= maxSteps)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& st = lane.patterns[static_cast<size_t> (patternIndex)]
                   .steps[static_cast<size_t> (stepIndex)];
    st.active = ! st.active;
    if (lane.mode == LaneMode::Drum)
        st.note = lane.defaultNote;
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::clearPattern (int laneIndex, int patternIndex)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& pat = lane.patterns[static_cast<size_t> (patternIndex)];
    for (auto& st : pat.steps)
    {
        st.active = false;
        st.accent = false;
        st.note = lane.defaultNote;
        st.velocity = 100;
        st.gateFraction = 0.5f;
    }
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::fillFourOnFloor (int laneIndex, int patternIndex, int note)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& pat = lane.patterns[static_cast<size_t> (patternIndex)];
    const int n = (note >= 0) ? juce::jlimit (0, 127, note) : lane.defaultNote;
    for (int i = 0; i < pat.lengthSteps; ++i)
    {
        auto& st = pat.steps[static_cast<size_t> (i)];
        st.active = (i % 4) == 0;
        st.note = n;
        st.velocity = (i % 16 == 0) ? 120 : 108;
        st.accent = (i % 16 == 0);
        st.gateFraction = 0.45f;
    }
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::fillOffbeatHats (int laneIndex, int patternIndex, int note)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& pat = lane.patterns[static_cast<size_t> (patternIndex)];
    const int n = (note >= 0) ? juce::jlimit (0, 127, note) : lane.defaultNote;
    for (int i = 0; i < pat.lengthSteps; ++i)
    {
        auto& st = pat.steps[static_cast<size_t> (i)];
        st.active = (i % 4) == 2;
        st.note = n;
        st.velocity = 105;
        st.accent = false;
        st.gateFraction = 0.4f;
    }
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::fillRollingBass (int laneIndex, int patternIndex, int rootNote)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& pat = lane.patterns[static_cast<size_t> (patternIndex)];
    const int root = juce::jlimit (12, 108, rootNote);
    for (int i = 0; i < pat.lengthSteps; ++i)
    {
        auto& st = pat.steps[static_cast<size_t> (i)];
        const int pos = i % 16;
        st.active = (pos % 4) != 0;
        st.note = (pos == 14) ? (root + 12) : ((pos == 11) ? (root + 7) : root);
        st.velocity = (pos % 4 == 2) ? 112 : 88;
        st.accent = (pos == 14);
        st.gateFraction = 0.55f;
    }
    editVersion.fetch_add (1, std::memory_order_release);
}

void StepSequencer::fillEuclidean (int laneIndex, int patternIndex, int pulses, int steps,
                                   int rotation, int note)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return;

    const juce::ScopedLock sl (lock);
    auto& lane = live.lanes[static_cast<size_t> (laneIndex)];
    auto& pat = lane.patterns[static_cast<size_t> (patternIndex)];
    const int total = juce::jlimit (1, pat.lengthSteps, steps);
    const int k = juce::jlimit (0, total, pulses);
    const int n = (note >= 0) ? juce::jlimit (0, 127, note) : lane.defaultNote;

    for (int i = 0; i < pat.lengthSteps; ++i)
    {
        auto& st = pat.steps[static_cast<size_t> (i)];
        const int shifted = ((i - rotation) % total + total) % total;
        const bool hit = (k > 0) && (((shifted + 1) * k) / total > (shifted * k) / total);
        st.active = hit;
        st.note = n;
        st.velocity = (shifted == 0) ? 118 : 98;
        st.accent = (shifted == 0);
        st.gateFraction = 0.45f;
    }
    editVersion.fetch_add (1, std::memory_order_release);
}

StepSequencer::Lane StepSequencer::getLaneCopy (int laneIndex) const
{
    if (laneIndex < 0 || laneIndex >= maxLanes)
        return {};
    const juce::ScopedLock sl (lock);
    return live.lanes[static_cast<size_t> (laneIndex)];
}

void StepSequencer::refreshAudioSnapshotIfNeeded()
{
    const uint64_t ver = editVersion.load (std::memory_order_acquire);
    if (ver == audioSnapshotVersion)
        return;
    if (lock.tryEnter())
    {
        audioSnapshot = live;
        audioSnapshotVersion = editVersion.load (std::memory_order_acquire);
        lock.exit();
    }
}

void StepSequencer::flushActiveNotes (const EventCallback& onEvent)
{
    for (int i = 0; i < maxLanes; ++i)
    {
        auto& active = activeNotes[static_cast<size_t> (i)];
        if (active.sounding)
        {
            if (onEvent)
            {
                NoteEvent ev;
                ev.laneIndex = i;
                ev.targetKind = active.targetKind;
                ev.midiChannel = active.midiChannel;
                ev.note = active.note;
                ev.velocity = 0;
                ev.isNoteOn = false;
                ev.sampleOffset = 0;
                onEvent (ev, audioSnapshot.lanes[static_cast<size_t> (i)].targetChainId);
            }
            active.sounding = false;
        }
    }
}

void StepSequencer::advanceBlock (int64_t blockStartSample,
                                  int numSamples,
                                  double sampleRate,
                                  double bpm,
                                  const EventCallback& onEvent)
{
    refreshAudioSnapshotIfNeeded();

    if (! running.load (std::memory_order_acquire)
        || numSamples <= 0 || sampleRate <= 0.0 || bpm <= 0.0)
    {
        flushActiveNotes (onEvent);
        return;
    }

    const double samplesPer16th = (sampleRate * 60.0) / (bpm * 4.0);
    if (samplesPer16th < 1.0)
        return;

    const int64_t blockEndSample = blockStartSample + numSamples;

    for (int i = 0; i < maxLanes; ++i)
    {
        auto& active = activeNotes[static_cast<size_t> (i)];
        const auto& lane = audioSnapshot.lanes[static_cast<size_t> (i)];
        if (! active.sounding)
            continue;

        if (lane.muted || active.offSample < blockEndSample)
        {
            const int offset = lane.muted
                ? 0
                : juce::jlimit (0, numSamples - 1, static_cast<int> (active.offSample - blockStartSample));
            if (onEvent)
            {
                NoteEvent ev;
                ev.laneIndex = i;
                ev.targetKind = active.targetKind;
                ev.midiChannel = active.midiChannel;
                ev.note = active.note;
                ev.velocity = 0;
                ev.isNoteOn = false;
                ev.sampleOffset = offset;
                onEvent (ev, lane.targetChainId);
            }
            active.sounding = false;
        }
    }

    const int64_t firstStep = static_cast<int64_t> (std::floor (static_cast<double> (blockStartSample) / samplesPer16th));
    const int64_t endStep   = static_cast<int64_t> (std::floor (static_cast<double> (blockEndSample - 1) / samplesPer16th));

    for (int64_t stepNum = firstStep; stepNum <= endStep; ++stepNum)
    {
        if (stepNum <= lastStepIndex)
            continue;

        const int64_t stepSample = static_cast<int64_t> (std::llround (static_cast<double> (stepNum) * samplesPer16th));
        if (stepSample < blockStartSample || stepSample >= blockEndSample)
            continue;

        lastStepIndex = stepNum;
        const int offset = juce::jlimit (0, numSamples - 1, static_cast<int> (stepSample - blockStartSample));

        if ((stepNum % 16) == 0)
        {
            const int queued = queuedPattern.exchange (-1, std::memory_order_acq_rel);
            if (queued >= 0 && queued < maxPatterns)
                activePattern.store (queued, std::memory_order_release);
        }

        const int patIdx = juce::jlimit (0, maxPatterns - 1,
                                         activePattern.load (std::memory_order_acquire));
        currentStep.store (static_cast<int> (stepNum % maxSteps), std::memory_order_release);

        for (int i = 0; i < maxLanes; ++i)
        {
            const auto& lane = audioSnapshot.lanes[static_cast<size_t> (i)];
            if (lane.muted)
                continue;

            const auto& pat = lane.patterns[static_cast<size_t> (patIdx)];
            const int len = clampLengthSteps (pat.lengthSteps);
            const int localStep = static_cast<int> (stepNum % len);
            const auto& st = pat.steps[static_cast<size_t> (localStep)];
            if (! st.active)
                continue;

            auto& active = activeNotes[static_cast<size_t> (i)];
            if (active.sounding && onEvent)
            {
                NoteEvent offEv;
                offEv.laneIndex = i;
                offEv.targetKind = active.targetKind;
                offEv.midiChannel = active.midiChannel;
                offEv.note = active.note;
                offEv.velocity = 0;
                offEv.isNoteOn = false;
                offEv.sampleOffset = offset;
                onEvent (offEv, lane.targetChainId);
            }

            const int note = (lane.mode == LaneMode::Drum) ? lane.defaultNote : st.note;
            const int vel  = st.accent ? 127 : juce::jlimit (1, 127, st.velocity);

            if (onEvent)
            {
                NoteEvent onEv;
                onEv.laneIndex = i;
                onEv.targetKind = lane.targetKind;
                onEv.midiChannel = lane.midiChannel;
                onEv.note = note;
                onEv.velocity = vel;
                onEv.isNoteOn = true;
                onEv.sampleOffset = offset;
                onEvent (onEv, lane.targetChainId);
            }

            const int64_t gateSamples = juce::jmax<int64_t> (
                1, static_cast<int64_t> (std::llround (samplesPer16th * static_cast<double> (st.gateFraction))));
            const int64_t offSample = stepSample + gateSamples;

            if (offSample < blockEndSample)
            {
                if (onEvent)
                {
                    NoteEvent offEv;
                    offEv.laneIndex = i;
                    offEv.targetKind = lane.targetKind;
                    offEv.midiChannel = lane.midiChannel;
                    offEv.note = note;
                    offEv.velocity = 0;
                    offEv.isNoteOn = false;
                    offEv.sampleOffset = juce::jlimit (offset, numSamples - 1,
                                                       static_cast<int> (offSample - blockStartSample));
                    onEvent (offEv, lane.targetChainId);
                }
                active.sounding = false;
            }
            else
            {
                active.sounding = true;
                active.note = note;
                active.midiChannel = lane.midiChannel;
                active.targetKind = lane.targetKind;
                active.offSample = offSample;
            }
        }
    }
}

juce::var StepSequencer::toVar() const
{
    const juce::ScopedLock sl (lock);
    auto* root = new juce::DynamicObject();
    root->setProperty ("version", 1);
    root->setProperty ("activePattern", activePattern.load (std::memory_order_acquire));

    juce::Array<juce::var> lanesArr;
    for (const auto& lane : live.lanes)
    {
        auto* lObj = new juce::DynamicObject();
        lObj->setProperty ("name", lane.name);
        lObj->setProperty ("mode", lane.mode == LaneMode::Melodic ? "melodic" : "drum");
        lObj->setProperty ("targetKind", lane.targetKind == TargetKind::MidiOut ? "midiOut" : "chain");
        lObj->setProperty ("targetChainId", lane.targetChainId);
        lObj->setProperty ("midiChannel", lane.midiChannel);
        lObj->setProperty ("defaultNote", lane.defaultNote);
        lObj->setProperty ("muted", lane.muted);

        juce::Array<juce::var> patsArr;
        for (const auto& pat : lane.patterns)
        {
            auto* pObj = new juce::DynamicObject();
            pObj->setProperty ("lengthSteps", pat.lengthSteps);
            juce::Array<juce::var> stepsArr;
            for (int s = 0; s < pat.lengthSteps; ++s)
            {
                const auto& st = pat.steps[static_cast<size_t> (s)];
                auto* sObj = new juce::DynamicObject();
                sObj->setProperty ("active", st.active);
                sObj->setProperty ("note", st.note);
                sObj->setProperty ("velocity", st.velocity);
                sObj->setProperty ("accent", st.accent);
                sObj->setProperty ("gate", static_cast<double> (st.gateFraction));
                stepsArr.add (juce::var (sObj));
            }
            pObj->setProperty ("steps", juce::var (stepsArr));
            patsArr.add (juce::var (pObj));
        }
        lObj->setProperty ("patterns", juce::var (patsArr));
        lanesArr.add (juce::var (lObj));
    }
    root->setProperty ("lanes", juce::var (lanesArr));
    return juce::var (root);
}

void StepSequencer::fromVar (const juce::var& v)
{
    auto* root = v.getDynamicObject();
    if (root == nullptr)
        return;

    const juce::ScopedLock sl (lock);
    initDefaults();

    if (root->hasProperty ("activePattern"))
        selectPatternImmediate (static_cast<int> (root->getProperty ("activePattern")));

    if (auto* lanesArr = root->getProperty ("lanes").getArray())
    {
        const int count = juce::jmin (maxLanes, lanesArr->size());
        for (int i = 0; i < count; ++i)
        {
            auto* lObj = (*lanesArr)[i].getDynamicObject();
            if (lObj == nullptr)
                continue;

            auto& lane = live.lanes[static_cast<size_t> (i)];
            if (lObj->hasProperty ("name"))
                lane.name = lObj->getProperty ("name").toString().trim().substring (0, 32);
            lane.mode = (lObj->getProperty ("mode").toString() == "melodic")
                ? LaneMode::Melodic : LaneMode::Drum;
            lane.targetKind = (lObj->getProperty ("targetKind").toString() == "midiOut")
                ? TargetKind::MidiOut : TargetKind::Chain;
            lane.targetChainId = lObj->getProperty ("targetChainId").toString().trim().substring (0, 32);
            lane.midiChannel = juce::jlimit (1, 16, static_cast<int> (lObj->getProperty ("midiChannel")));
            lane.defaultNote = juce::jlimit (0, 127, static_cast<int> (lObj->getProperty ("defaultNote")));
            lane.muted = static_cast<bool> (lObj->getProperty ("muted"));

            if (auto* patsArr = lObj->getProperty ("patterns").getArray())
            {
                const int pCount = juce::jmin (maxPatterns, patsArr->size());
                for (int p = 0; p < pCount; ++p)
                {
                    auto* pObj = (*patsArr)[p].getDynamicObject();
                    if (pObj == nullptr)
                        continue;

                    auto& pat = lane.patterns[static_cast<size_t> (p)];
                    pat.lengthSteps = clampLengthSteps (static_cast<int> (pObj->getProperty ("lengthSteps")));
                    if (auto* stepsArr = pObj->getProperty ("steps").getArray())
                    {
                        const int sCount = juce::jmin (maxSteps, stepsArr->size());
                        for (int s = 0; s < sCount; ++s)
                        {
                            auto* sObj = (*stepsArr)[s].getDynamicObject();
                            if (sObj == nullptr)
                                continue;
                            auto& st = pat.steps[static_cast<size_t> (s)];
                            st.active = static_cast<bool> (sObj->getProperty ("active"));
                            st.note = juce::jlimit (0, 127, static_cast<int> (sObj->getProperty ("note")));
                            st.velocity = juce::jlimit (1, 127, static_cast<int> (sObj->getProperty ("velocity")));
                            st.accent = static_cast<bool> (sObj->getProperty ("accent"));
                            st.gateFraction = juce::jlimit (0.1f, 0.95f,
                                                            static_cast<float> (sObj->getProperty ("gate")));
                        }
                    }
                }
            }
        }
    }

    editVersion.fetch_add (1, std::memory_order_release);
}

// =============================================================================
// JamSetStore (0074)
// =============================================================================

JamSetStore::JamSetStore (juce::File directory)
    : folder (std::move (directory))
{
}

juce::String JamSetStore::sanitiseId (const juce::String& raw)
{
    juce::String out;
    for (int i = 0; i < raw.length(); ++i)
    {
        const auto c = raw[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '-' || c == '_')
        {
            out += juce::String::charToString (c);
        }
        else if (c == ' ' && out.isNotEmpty() && ! out.endsWithChar ('-'))
        {
            out += '-';
        }
        if (out.length() >= 48)
            break;
    }
    return out.trimCharactersAtEnd ("-").toLowerCase();
}

juce::File JamSetStore::fileForId (const juce::String& id) const
{
    const auto safe = sanitiseId (id);
    if (safe.isEmpty() || folder == juce::File())
        return {};
    const auto candidate = folder.getChildFile (safe + ".json");
    if (! candidate.isAChildOf (folder))
        return {};
    return candidate;
}

std::vector<JamSetSummary> JamSetStore::listSets() const
{
    std::vector<JamSetSummary> out;
    if (! folder.isDirectory())
        return out;

    const auto files = folder.findChildFiles (juce::File::findFiles, false, "*.json");
    for (const auto& f : files)
    {
        const auto parsed = juce::JSON::parse (f.loadFileAsString());
        if (auto* obj = parsed.getDynamicObject())
        {
            JamSetSummary s;
            s.id   = f.getFileNameWithoutExtension();
            s.name = obj->getProperty ("name").toString().trim();
            if (s.name.isEmpty())
                s.name = s.id;
            const double b = static_cast<double> (obj->getProperty ("bpm"));
            s.bpm = (b >= 20.0 && b <= 300.0) ? b : 124.0;
            out.push_back (std::move (s));
        }
    }
    std::sort (out.begin(), out.end(), [] (const JamSetSummary& a, const JamSetSummary& b)
    {
        return a.name.compareIgnoreCase (b.name) < 0;
    });
    return out;
}

bool JamSetStore::saveSet (const JamSetDocument& doc, juce::String& outId, juce::String& outError) const
{
    if (folder == juce::File())
    {
        outError = "Jam set folder not configured.";
        return false;
    }
    if (! folder.isDirectory() && ! folder.createDirectory())
    {
        outError = "Could not create jam-sets folder.";
        return false;
    }

    const juce::String cleanName = doc.name.trim().isNotEmpty() ? doc.name.trim().substring (0, 64) : "Jam Set";
    juce::String id = sanitiseId (doc.id.isNotEmpty() ? doc.id : cleanName);
    if (id.isEmpty())
        id = "jam-" + juce::String (juce::Time::currentTimeMillis());

    const auto file = fileForId (id);
    if (file == juce::File())
    {
        outError = "Invalid jam set id.";
        return false;
    }

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("version", 1);
    obj->setProperty ("id", id);
    obj->setProperty ("name", cleanName);
    obj->setProperty ("bpm", juce::jlimit (20.0, 300.0, doc.bpm));
    obj->setProperty ("sequencer", doc.sequencerState);
    juce::Array<juce::var> barsArr;
    for (int b : doc.loopLaneBars)
        barsArr.add (b);
    obj->setProperty ("loopLaneBars", juce::var (barsArr));

    juce::TemporaryFile tmp (file);
    if (! tmp.getFile().replaceWithText (juce::JSON::toString (juce::var (obj), true))
        || ! tmp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not write jam set file.";
        return false;
    }

    outId = id;
    return true;
}

bool JamSetStore::loadSet (const juce::String& id, JamSetDocument& outDoc, juce::String& outError) const
{
    const auto file = fileForId (id);
    if (! file.existsAsFile())
    {
        outError = "Jam set not found.";
        return false;
    }
    const auto parsed = juce::JSON::parse (file.loadFileAsString());
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
    {
        outError = "Jam set file is corrupted.";
        return false;
    }

    outDoc.id = file.getFileNameWithoutExtension();
    outDoc.name = obj->getProperty ("name").toString().trim();
    if (outDoc.name.isEmpty())
        outDoc.name = outDoc.id;
    const double b = static_cast<double> (obj->getProperty ("bpm"));
    outDoc.bpm = (b >= 20.0 && b <= 300.0) ? b : 124.0;
    outDoc.sequencerState = obj->getProperty ("sequencer");
    outDoc.loopLaneBars = { 4, 4, 4, 4 };
    if (auto* arr = obj->getProperty ("loopLaneBars").getArray())
    {
        for (int i = 0; i < juce::jmin (4, arr->size()); ++i)
            outDoc.loopLaneBars[static_cast<size_t> (i)] = juce::jlimit (1, 16, static_cast<int> ((*arr)[i]));
    }
    return true;
}

bool JamSetStore::deleteSet (const juce::String& id) const
{
    const auto file = fileForId (id);
    if (! file.existsAsFile())
        return false;
    return file.deleteFile();
}
