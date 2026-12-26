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
    const char* defaultNames[maxLanes] = { "Kick", "Hat", "Perc", "Bass", "Snare", "Open Hat", "Clap", "Synth" };
    const int   defaultNotes[maxLanes] = { 36, 42, 39, 36, 38, 46, 39, 48 };
    const LaneMode defaultModes[maxLanes] = {
        LaneMode::Drum, LaneMode::Drum, LaneMode::Drum, LaneMode::Melodic,
        LaneMode::Drum, LaneMode::Drum, LaneMode::Drum, LaneMode::Melodic
    };

    chainEnabled.store (false, std::memory_order_release);
    const int defaultChainBars[maxPatterns] = { 2, 2, 0, 0 };
    for (int i = 0; i < maxPatterns; ++i)
        chainBars[static_cast<size_t> (i)].store (defaultChainBars[i], std::memory_order_release);
    chainBarCounter = 0;

    live.numLanes = 4;
    for (int i = 0; i < maxLanes; ++i)
    {
        auto& lane = live.lanes[static_cast<size_t> (i)];
        lane.name = defaultNames[i];
        lane.mode = defaultModes[i];
        lane.targetKind = TargetKind::Chain;
        lane.targetChainId = "chain0";
        lane.midiChannel = (i % 16) + 1;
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
    phaseResetPending.store (true, std::memory_order_release);
    currentStep.store (0, std::memory_order_release);
    chainBarCounter = 0;
}

void StepSequencer::selectPatternImmediate (int patternIndex)
{
    const int clamped = juce::jlimit (0, maxPatterns - 1, patternIndex);
    activePattern.store (clamped, std::memory_order_release);
    queuedPattern.store (-1, std::memory_order_release);
    chainBarCounter = 0;
}

void StepSequencer::setPatternChainEnabled (bool enabled)
{
    chainEnabled.store (enabled, std::memory_order_release);
}

void StepSequencer::setPatternChainBars (int patternIndex, int bars)
{
    if (patternIndex < 0 || patternIndex >= maxPatterns)
        return;
    chainBars[static_cast<size_t> (patternIndex)].store (juce::jlimit (0, 16, bars),
                                                         std::memory_order_release);
}

int StepSequencer::getPatternChainBars (int patternIndex) const
{
    if (patternIndex < 0 || patternIndex >= maxPatterns)
        return 0;
    return chainBars[static_cast<size_t> (patternIndex)].load (std::memory_order_acquire);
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

int StepSequencer::getNumLanes() const
{
    const juce::ScopedLock sl (lock);
    return live.numLanes;
}

int StepSequencer::addLane (int cloneFromLane)
{
    const juce::ScopedLock sl (lock);
    if (live.numLanes >= maxLanes)
        return -1;

    const int newIdx = live.numLanes++;
    auto& dst = live.lanes[static_cast<size_t> (newIdx)];
    if (cloneFromLane >= 0 && cloneFromLane < newIdx)
    {
        const auto& src = live.lanes[static_cast<size_t> (cloneFromLane)];
        dst.name = src.name + " " + juce::String (newIdx + 1);
        dst.mode = src.mode;
        dst.targetKind = src.targetKind;
        dst.targetChainId = src.targetChainId;
        dst.midiChannel = src.midiChannel;
        dst.defaultNote = juce::jlimit (0, 127, src.defaultNote + 2);
        dst.muted = false;
    }
    else
    {
        dst.name = "Lane " + juce::String (newIdx + 1);
        dst.mode = LaneMode::Drum;
        dst.targetKind = TargetKind::Chain;
        dst.targetChainId = "chain0";
        dst.midiChannel = (newIdx % 16) + 1;
        dst.defaultNote = juce::jlimit (0, 127, 36 + newIdx * 2);
        dst.muted = false;
    }
    for (auto& pat : dst.patterns)
    {
        pat.lengthSteps = 16;
        for (auto& st : pat.steps)
        {
            st = {};
            st.note = dst.defaultNote;
        }
    }
    editVersion.fetch_add (1, std::memory_order_release);
    return newIdx;
}

bool StepSequencer::removeLane (int laneIndex)
{
    const juce::ScopedLock sl (lock);
    if (live.numLanes <= 1 || laneIndex < 0 || laneIndex >= live.numLanes)
        return false;

    for (int i = laneIndex; i < live.numLanes - 1; ++i)
        live.lanes[static_cast<size_t> (i)] = live.lanes[static_cast<size_t> (i + 1)];
    --live.numLanes;
    editVersion.fetch_add (1, std::memory_order_release);
    return true;
}

void StepSequencer::triggerPreviewNote (int laneIndex, int note, int velocity)
{
    const uint32_t l = static_cast<uint32_t> (juce::jlimit (0, maxLanes - 1, laneIndex));
    const uint32_t n = static_cast<uint32_t> (juce::jlimit (0, 127, note));
    const uint32_t v = static_cast<uint32_t> (juce::jlimit (1, 127, velocity));
    const uint32_t packed = (1u << 24) | (l << 16) | (n << 8) | v;
    pendingPreview.store (packed, std::memory_order_release);
}

void StepSequencer::processPreview (int numSamples, double sampleRate, const EventCallback& onEvent)
{
    refreshAudioSnapshotIfNeeded();
    if (numSamples <= 0 || sampleRate <= 0.0)
        return;

    // 1. Handle active preview note-off expiry.
    if (activePreview.sounding)
    {
        if (activePreview.remainingSamples < numSamples)
        {
            if (onEvent)
            {
                NoteEvent offEv;
                offEv.laneIndex    = activePreview.laneIndex;
                offEv.targetKind   = activePreview.targetKind;
                offEv.midiChannel  = activePreview.midiChannel;
                offEv.note         = activePreview.note;
                offEv.velocity     = 0;
                offEv.isNoteOn     = false;
                offEv.sampleOffset = juce::jlimit (0, numSamples - 1, activePreview.remainingSamples);
                onEvent (offEv, audioSnapshot.lanes[static_cast<size_t> (activePreview.laneIndex)].targetChainId);
            }
            activePreview.sounding = false;
        }
        else
        {
            activePreview.remainingSamples -= numSamples;
        }
    }

    // 2. Consume a newly triggered preview note.
    const uint32_t packed = pendingPreview.exchange (0u, std::memory_order_acq_rel);
    if (packed == 0u)
        return;

    const int laneIdx = juce::jlimit (0, juce::jmax (0, audioSnapshot.numLanes - 1),
                                      static_cast<int> ((packed >> 16) & 0xFFu));
    const int note = static_cast<int> ((packed >> 8) & 0x7Fu);
    const int vel  = static_cast<int> (packed & 0x7Fu);
    const auto& lane = audioSnapshot.lanes[static_cast<size_t> (laneIdx)];

    // Cut previous preview note if still ringing.
    if (activePreview.sounding && onEvent)
    {
        NoteEvent offEv;
        offEv.laneIndex    = activePreview.laneIndex;
        offEv.targetKind   = activePreview.targetKind;
        offEv.midiChannel  = activePreview.midiChannel;
        offEv.note         = activePreview.note;
        offEv.velocity     = 0;
        offEv.isNoteOn     = false;
        offEv.sampleOffset = 0;
        onEvent (offEv, audioSnapshot.lanes[static_cast<size_t> (activePreview.laneIndex)].targetChainId);
        activePreview.sounding = false;
    }

    if (onEvent)
    {
        NoteEvent onEv;
        onEv.laneIndex    = laneIdx;
        onEv.targetKind   = lane.targetKind;
        onEv.midiChannel  = lane.midiChannel;
        onEv.note         = note;
        onEv.velocity     = vel;
        onEv.isNoteOn     = true;
        onEv.sampleOffset = 0;
        onEvent (onEv, lane.targetChainId);
    }

    activePreview.sounding         = true;
    activePreview.laneIndex        = laneIdx;
    activePreview.note             = note;
    activePreview.midiChannel      = lane.midiChannel;
    activePreview.targetKind       = lane.targetKind;
    activePreview.remainingSamples = juce::jmax (1, static_cast<int> (sampleRate * 0.14));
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
    for (auto& pn : pat.polyNotes)
        pn = {};
    editVersion.fetch_add (1, std::memory_order_release);
}

bool StepSequencer::transposePattern (int laneIndex, int patternIndex, int semitones)
{
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns)
        return false;

    const juce::ScopedLock sl (lock);
    auto& pat = live.lanes[static_cast<size_t> (laneIndex)]
                    .patterns[static_cast<size_t> (patternIndex)];
    for (auto& st : pat.steps)
    {
        if (st.active)
            st.note = juce::jlimit (0, 127, st.note + semitones);
    }
    for (auto& pn : pat.polyNotes)
    {
        if (pn.active)
            pn.note = juce::jlimit (0, 127, pn.note + semitones);
    }
    editVersion.fetch_add (1, std::memory_order_release);
    return true;
}

bool StepSequencer::copyBar (int laneIndex, int patternIndex, int srcBar, int dstBar)
{
    constexpr int stepsPerBar = 16;
    const int maxBars = maxSteps / stepsPerBar; // 4
    if (laneIndex < 0 || laneIndex >= maxLanes || patternIndex < 0 || patternIndex >= maxPatterns
        || srcBar < 0 || srcBar >= maxBars || dstBar < 0 || dstBar >= maxBars)
        return false;

    const juce::ScopedLock sl (lock);
    auto& pat = live.lanes[static_cast<size_t> (laneIndex)]
                    .patterns[static_cast<size_t> (patternIndex)];

    const int srcStart = srcBar * stepsPerBar;
    const int dstStart = dstBar * stepsPerBar;
    const int shift = dstStart - srcStart;

    // Snapshot the source bar first so a self-copy (srcBar == dstBar) and a
    // copy onto a bar that overlaps the source cannot destroy it mid-copy.
    std::array<Step, stepsPerBar> srcSteps {};
    for (int i = 0; i < stepsPerBar; ++i)
        srcSteps[static_cast<size_t> (i)] = pat.steps[static_cast<size_t> (srcStart + i)];

    std::array<PolyNote, maxPolyNotesPerPattern> srcPolyNotes {};
    int numSrcPolyNotes = 0;
    for (const auto& pn : pat.polyNotes)
    {
        if (pn.active && pn.step >= srcStart && pn.step < srcStart + stepsPerBar)
            srcPolyNotes[static_cast<size_t> (numSrcPolyNotes++)] = pn;
    }

    if ((dstBar + 1) * stepsPerBar > pat.lengthSteps)
        pat.lengthSteps = juce::jmin (maxSteps, (dstBar + 1) * stepsPerBar);

    for (int i = 0; i < stepsPerBar; ++i)
        pat.steps[static_cast<size_t> (dstStart + i)] = srcSteps[static_cast<size_t> (i)];

    // Replace the destination bar's poly notes with the shifted source ones.
    for (auto& pn : pat.polyNotes)
    {
        if (pn.active && pn.step >= dstStart && pn.step < dstStart + stepsPerBar)
            pn = {};
    }
    for (int i = 0; i < numSrcPolyNotes; ++i)
    {
        const auto& src = srcPolyNotes[static_cast<size_t> (i)];
        const int newStep = juce::jlimit (0, maxSteps - 1, src.step + shift);
        for (auto& pn : pat.polyNotes)
        {
            if (! pn.active)
            {
                pn = src;
                pn.step = newStep;
                pn.lengthSteps = juce::jlimit (1, maxSteps, src.lengthSteps);
                pn.velocity = juce::jlimit (1, 127, src.velocity);
                pn.note = juce::jlimit (0, 127, src.note);
                break;
            }
        }
    }

    editVersion.fetch_add (1, std::memory_order_release);
    return true;
}

bool StepSequencer::togglePolyNote (int laneIndex, int patternIndex, int stepIndex,
                                    int note, int lengthSteps, int velocity)
{
    if (laneIndex < 0 || laneIndex >= maxLanes
        || patternIndex < 0 || patternIndex >= maxPatterns
        || stepIndex < 0 || stepIndex >= maxSteps)
        return false;

    const int clampedNote = juce::jlimit (0, 127, note);
    const int clampedLen  = juce::jlimit (1, maxSteps, lengthSteps);
    const int clampedVel  = juce::jlimit (1, 127, velocity);

    const juce::ScopedLock sl (lock);
    auto& pat = live.lanes[static_cast<size_t> (laneIndex)]
                    .patterns[static_cast<size_t> (patternIndex)];

    // If a note already exists at (stepIndex, clampedNote), remove it.
    for (auto& pn : pat.polyNotes)
    {
        if (pn.active && pn.step == stepIndex && pn.note == clampedNote)
        {
            pn.active = false;
            editVersion.fetch_add (1, std::memory_order_release);
            return false;
        }
    }

    // Otherwise insert into the first free slot.
    for (auto& pn : pat.polyNotes)
    {
        if (! pn.active)
        {
            pn.active = true;
            pn.step = stepIndex;
            pn.note = clampedNote;
            pn.lengthSteps = clampedLen;
            pn.velocity = clampedVel;
            editVersion.fetch_add (1, std::memory_order_release);
            return true;
        }
    }
    return false;
}

bool StepSequencer::setPolyNote (int laneIndex, int patternIndex, int stepIndex,
                                 int note, int lengthSteps, int velocity)
{
    if (laneIndex < 0 || laneIndex >= maxLanes
        || patternIndex < 0 || patternIndex >= maxPatterns
        || stepIndex < 0 || stepIndex >= maxSteps)
        return false;

    const int clampedNote = juce::jlimit (0, 127, note);
    const int clampedLen  = juce::jlimit (1, maxSteps - stepIndex, lengthSteps);
    const int clampedVel  = juce::jlimit (1, 127, velocity);

    const juce::ScopedLock sl (lock);
    auto& pat = live.lanes[static_cast<size_t> (laneIndex)]
                    .patterns[static_cast<size_t> (patternIndex)];

    for (auto& pn : pat.polyNotes)
    {
        if (pn.active && pn.step == stepIndex && pn.note == clampedNote)
        {
            pn.lengthSteps = clampedLen;
            pn.velocity = clampedVel;
            editVersion.fetch_add (1, std::memory_order_release);
            return true;
        }
    }

    for (auto& pn : pat.polyNotes)
    {
        if (! pn.active)
        {
            pn.active = true;
            pn.step = stepIndex;
            pn.note = clampedNote;
            pn.lengthSteps = clampedLen;
            pn.velocity = clampedVel;
            editVersion.fetch_add (1, std::memory_order_release);
            return true;
        }
    }
    return false;
}

void StepSequencer::setRecordArmedLane (int laneIndex)
{
    const int clamped = (laneIndex >= 0 && laneIndex < maxLanes) ? laneIndex : -1;
    recordArmedLane.store (clamped, std::memory_order_release);
}

void StepSequencer::captureLiveMidi (const juce::MidiBuffer& incomingMidi,
                                     int64_t blockStartSample,
                                     int numSamples,
                                     double sampleRate,
                                     double bpm)
{
    const int armed = recordArmedLane.load (std::memory_order_acquire);
    if (armed < 0 || armed >= maxLanes || ! running.load (std::memory_order_acquire)
        || numSamples <= 0 || sampleRate <= 0.0 || bpm <= 0.0)
        return;

    const double samplesPer16th = (sampleRate * 60.0) / (bpm * 4.0);
    if (samplesPer16th < 1.0)
        return;

    const int patIdx = juce::jlimit (0, maxPatterns - 1,
                                     activePattern.load (std::memory_order_acquire));
    const int patLen = clampLengthSteps (
        audioSnapshot.lanes[static_cast<size_t> (armed)]
            .patterns[static_cast<size_t> (patIdx)].lengthSteps);

    for (const auto metadata : incomingMidi)
    {
        const auto msg = metadata.getMessage();
        const int64_t absSample = blockStartSample + metadata.samplePosition;
        const int64_t qStep = static_cast<int64_t> (std::llround (static_cast<double> (absSample) / samplesPer16th));

        if (msg.isNoteOn())
        {
            const int n = msg.getNoteNumber();
            const int v = juce::jlimit (1, 127, static_cast<int> (msg.getVelocity()));
            // Track in heldRecNotes so Note-Off computes the held length.
            for (auto& h : heldRecNotes)
            {
                if (! h.held || (h.note == n && h.laneIndex == armed))
                {
                    h.held = true;
                    h.note = n;
                    h.velocity = v;
                    h.laneIndex = armed;
                    h.pattern = patIdx;
                    h.startStep = qStep;
                    break;
                }
            }
        }
        else if (msg.isNoteOff())
        {
            const int n = msg.getNoteNumber();
            for (auto& h : heldRecNotes)
            {
                if (h.held && h.note == n && h.laneIndex == armed)
                {
                    h.held = false;
                    const int dur = juce::jlimit (1, patLen,
                                                  static_cast<int> (juce::jmax<int64_t> (1, qStep - h.startStep)));
                    const int localStep = static_cast<int> (((h.startStep % patLen) + patLen) % patLen);
                    const auto w = recWriteIdx.load (std::memory_order_relaxed);
                    const auto r = recReadIdx.load (std::memory_order_acquire);
                    if (w - r < static_cast<uint32_t> (recRingCapacity))
                    {
                        recRing[w & recRingMask] = RecordedNote {
                            h.laneIndex, h.pattern, localStep, h.note, dur, h.velocity
                        };
                        recWriteIdx.store (w + 1, std::memory_order_release);
                    }
                    break;
                }
            }
        }
    }
}

bool StepSequencer::drainRecordedNotes()
{
    bool any = false;
    auto r = recReadIdx.load (std::memory_order_relaxed);
    const auto w = recWriteIdx.load (std::memory_order_acquire);
    if (r == w)
        return false;

    const juce::ScopedLock sl (lock);
    while (r != w)
    {
        const auto rec = recRing[r & recRingMask];
        ++r;
        if (rec.laneIndex < 0 || rec.laneIndex >= maxLanes
            || rec.pattern < 0 || rec.pattern >= maxPatterns
            || rec.step < 0 || rec.step >= maxSteps)
            continue;

        auto& pat = live.lanes[static_cast<size_t> (rec.laneIndex)]
                        .patterns[static_cast<size_t> (rec.pattern)];
        // Overwrite existing note at same (step, note) or insert into first free slot.
        bool placed = false;
        for (auto& pn : pat.polyNotes)
        {
            if (pn.active && pn.step == rec.step && pn.note == rec.note)
            {
                pn.lengthSteps = juce::jlimit (1, maxSteps, rec.lengthSteps);
                pn.velocity = juce::jlimit (1, 127, rec.velocity);
                placed = true;
                any = true;
                break;
            }
        }
        if (! placed)
        {
            for (auto& pn : pat.polyNotes)
            {
                if (! pn.active)
                {
                    pn.active = true;
                    pn.step = rec.step;
                    pn.note = juce::jlimit (0, 127, rec.note);
                    pn.lengthSteps = juce::jlimit (1, maxSteps, rec.lengthSteps);
                    pn.velocity = juce::jlimit (1, 127, rec.velocity);
                    any = true;
                    break;
                }
            }
        }
    }
    recReadIdx.store (r, std::memory_order_release);
    if (any)
        editVersion.fetch_add (1, std::memory_order_release);
    return any;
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
    for (auto& active : activeNotes)
    {
        if (active.sounding)
        {
            if (onEvent && active.laneIndex >= 0 && active.laneIndex < maxLanes)
            {
                NoteEvent ev;
                ev.laneIndex = active.laneIndex;
                ev.targetKind = active.targetKind;
                ev.midiChannel = active.midiChannel;
                ev.note = active.note;
                ev.velocity = 0;
                ev.isNoteOn = false;
                ev.sampleOffset = 0;
                onEvent (ev, audioSnapshot.lanes[static_cast<size_t> (active.laneIndex)].targetChainId);
            }
            active.sounding = false;
        }
    }
}

void StepSequencer::registerActiveNote (int laneIndex, TargetKind targetKind, int midiChannel,
                                        int note, int64_t offSample, const EventCallback& onEvent,
                                        int offset)
{
    // If the same note on the same lane is already sounding, close it first.
    for (auto& active : activeNotes)
    {
        if (active.sounding && active.laneIndex == laneIndex && active.note == note)
        {
            if (onEvent)
            {
                NoteEvent offEv;
                offEv.laneIndex = laneIndex;
                offEv.targetKind = active.targetKind;
                offEv.midiChannel = active.midiChannel;
                offEv.note = active.note;
                offEv.velocity = 0;
                offEv.isNoteOn = false;
                offEv.sampleOffset = offset;
                onEvent (offEv, audioSnapshot.lanes[static_cast<size_t> (laneIndex)].targetChainId);
            }
            active.sounding = false;
            break;
        }
    }

    for (auto& active : activeNotes)
    {
        if (! active.sounding)
        {
            active.sounding = true;
            active.laneIndex = laneIndex;
            active.targetKind = targetKind;
            active.midiChannel = midiChannel;
            active.note = note;
            active.offSample = offSample;
            return;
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

    if (phaseResetPending.exchange (false, std::memory_order_acq_rel))
    {
        lastStepIndex = -1;
        chainBarCounter = 0;
    }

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

    for (auto& active : activeNotes)
    {
        if (! active.sounding || active.laneIndex < 0 || active.laneIndex >= maxLanes)
            continue;

        const auto& lane = audioSnapshot.lanes[static_cast<size_t> (active.laneIndex)];
        if (lane.muted || active.offSample < blockEndSample)
        {
            const int offset = lane.muted
                ? 0
                : juce::jlimit (0, numSamples - 1, static_cast<int> (active.offSample - blockStartSample));
            if (onEvent)
            {
                NoteEvent ev;
                ev.laneIndex = active.laneIndex;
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
            {
                activePattern.store (queued, std::memory_order_release);
                chainBarCounter = 0;
            }
            else if (stepNum > 0 && chainEnabled.load (std::memory_order_acquire))
            {
                // Bar boundary (step 0 of a new bar, not the first step):
                // count the bar just finished against the active pattern's
                // chain length and advance to the next enabled pattern.
                ++chainBarCounter;
                const int currentPat = juce::jlimit (0, maxPatterns - 1,
                                                     activePattern.load (std::memory_order_acquire));
                const int targetBars = chainBars[static_cast<size_t> (currentPat)]
                                           .load (std::memory_order_acquire);
                if (targetBars <= 0 || chainBarCounter >= targetBars)
                {
                    int nextPattern = -1;
                    for (int offset = 1; offset <= maxPatterns; ++offset)
                    {
                        const int idx = (currentPat + offset) % maxPatterns;
                        if (chainBars[static_cast<size_t> (idx)].load (std::memory_order_acquire) > 0)
                        {
                            nextPattern = idx;
                            break;
                        }
                    }
                    if (nextPattern >= 0 && nextPattern != currentPat)
                        activePattern.store (nextPattern, std::memory_order_release);
                    // Switched, only enabled pattern (wrapped to itself), or
                    // none enabled: restart the count for the pattern now
                    // playing.
                    chainBarCounter = 0;
                }
            }
        }

        const int patIdx = juce::jlimit (0, maxPatterns - 1,
                                         activePattern.load (std::memory_order_acquire));
        currentStep.store (static_cast<int> (stepNum % maxSteps), std::memory_order_release);

        const int activeLaneCount = juce::jlimit (1, maxLanes, audioSnapshot.numLanes);
        for (int i = 0; i < activeLaneCount; ++i)
        {
            const auto& lane = audioSnapshot.lanes[static_cast<size_t> (i)];
            if (lane.muted)
                continue;

            const auto& pat = lane.patterns[static_cast<size_t> (patIdx)];
            const int len = clampLengthSteps (pat.lengthSteps);
            const int localStep = static_cast<int> (stepNum % len);

            // 1. Standard step-grid trigger (Drum / single-note Melodic).
            const auto& st = pat.steps[static_cast<size_t> (localStep)];
            if (st.active)
            {
                const int note = (lane.mode == LaneMode::Drum) ? lane.defaultNote : st.note;
                const int vel  = st.accent ? 127 : juce::jlimit (1, 127, st.velocity);
                const int64_t gateSamples = juce::jmax<int64_t> (
                    1, static_cast<int64_t> (std::llround (samplesPer16th * static_cast<double> (st.gateFraction))));
                const int64_t offSample = stepSample + gateSamples;

                registerActiveNote (i, lane.targetKind, lane.midiChannel, note, offSample, onEvent, offset);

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
                    for (auto& a : activeNotes)
                        if (a.sounding && a.laneIndex == i && a.note == note)
                            a.sounding = false;
                }
            }

            // 2. Polyphonic Piano Roll notes starting at `localStep` (0077).
            for (const auto& pn : pat.polyNotes)
            {
                if (! pn.active || pn.step != localStep)
                    continue;

                // Multi-step notes sustain almost to the end of their span
                // (and tie fully across the bar when they fill the pattern)
                // so held notes/drones loop without an audible gap.
                const double gateFraction = pn.lengthSteps >= pat.lengthSteps ? 1.0
                                          : pn.lengthSteps > 1               ? 0.985
                                                                             : 0.92;
                const int64_t gateSamples = juce::jmax<int64_t> (
                    1, static_cast<int64_t> (std::llround (samplesPer16th * static_cast<double> (juce::jmax (1, pn.lengthSteps)) * gateFraction)));
                const int64_t offSample = stepSample + gateSamples;

                registerActiveNote (i, lane.targetKind, lane.midiChannel, pn.note, offSample, onEvent, offset);

                if (onEvent)
                {
                    NoteEvent onEv;
                    onEv.laneIndex = i;
                    onEv.targetKind = lane.targetKind;
                    onEv.midiChannel = lane.midiChannel;
                    onEv.note = pn.note;
                    onEv.velocity = juce::jlimit (1, 127, pn.velocity);
                    onEv.isNoteOn = true;
                    onEv.sampleOffset = offset;
                    onEvent (onEv, lane.targetChainId);
                }

                if (offSample < blockEndSample)
                {
                    if (onEvent)
                    {
                        NoteEvent offEv;
                        offEv.laneIndex = i;
                        offEv.targetKind = lane.targetKind;
                        offEv.midiChannel = lane.midiChannel;
                        offEv.note = pn.note;
                        offEv.velocity = 0;
                        offEv.isNoteOn = false;
                        offEv.sampleOffset = juce::jlimit (offset, numSamples - 1,
                                                           static_cast<int> (offSample - blockStartSample));
                        onEvent (offEv, lane.targetChainId);
                    }
                    for (auto& a : activeNotes)
                        if (a.sounding && a.laneIndex == i && a.note == pn.note)
                            a.sounding = false;
                }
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
    root->setProperty ("chainEnabled", chainEnabled.load (std::memory_order_acquire));
    {
        juce::Array<juce::var> chainBarsArr;
        for (int i = 0; i < maxPatterns; ++i)
            chainBarsArr.add (chainBars[static_cast<size_t> (i)].load (std::memory_order_acquire));
        root->setProperty ("chainBars", juce::var (chainBarsArr));
    }

    juce::Array<juce::var> lanesArr;
    const int laneCount = juce::jlimit (1, maxLanes, live.numLanes);
    for (int li = 0; li < laneCount; ++li)
    {
        const auto& lane = live.lanes[static_cast<size_t> (li)];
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
            juce::Array<juce::var> polyArr;
            for (const auto& pn : pat.polyNotes)
            {
                if (! pn.active)
                    continue;
                auto* pnObj = new juce::DynamicObject();
                pnObj->setProperty ("step", pn.step);
                pnObj->setProperty ("note", pn.note);
                pnObj->setProperty ("lengthSteps", pn.lengthSteps);
                pnObj->setProperty ("velocity", pn.velocity);
                polyArr.add (juce::var (pnObj));
            }
            pObj->setProperty ("polyNotes", juce::var (polyArr));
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

    // Pattern chaining (backward-compatible: absent fields keep the defaults
    // set by initDefaults() above — disabled, { 2, 2, 0, 0 }).
    if (root->hasProperty ("chainEnabled"))
        chainEnabled.store (static_cast<bool> (root->getProperty ("chainEnabled")),
                            std::memory_order_release);
    if (auto* chainBarsArr = root->getProperty ("chainBars").getArray())
    {
        const int count = juce::jmin (maxPatterns, chainBarsArr->size());
        for (int i = 0; i < count; ++i)
            chainBars[static_cast<size_t> (i)].store (
                juce::jlimit (0, 16, static_cast<int> ((*chainBarsArr)[i])),
                std::memory_order_release);
    }
    chainBarCounter = 0;

    if (auto* lanesArr = root->getProperty ("lanes").getArray())
    {
        const int count = juce::jlimit (1, maxLanes, lanesArr->size());
        live.numLanes = count;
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
                    if (auto* polyArr = pObj->getProperty ("polyNotes").getArray())
                    {
                        int dstIdx = 0;
                        for (int k = 0; k < polyArr->size() && dstIdx < maxPolyNotesPerPattern; ++k)
                        {
                            auto* pnObj = (*polyArr)[k].getDynamicObject();
                            if (pnObj == nullptr)
                                continue;
                            auto& pn = pat.polyNotes[static_cast<size_t> (dstIdx++)];
                            pn.active = true;
                            pn.step = juce::jlimit (0, maxSteps - 1, static_cast<int> (pnObj->getProperty ("step")));
                            pn.note = juce::jlimit (0, 127, static_cast<int> (pnObj->getProperty ("note")));
                            pn.lengthSteps = juce::jlimit (1, maxSteps, static_cast<int> (pnObj->getProperty ("lengthSteps")));
                            pn.velocity = juce::jlimit (1, 127, static_cast<int> (pnObj->getProperty ("velocity")));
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
    if (folder == juce::File())
        folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                     .getChildFile ("Retrokielto")
                     .getChildFile ("jam-sets");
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
            s.key = obj->getProperty ("key").toString();
            s.color = obj->getProperty ("color").toString();
            s.tags = obj->getProperty ("tags").toString();
            s.comments = obj->getProperty ("comments").toString();
            s.favourite = static_cast<bool> (obj->getProperty ("favourite"));
            s.updatedAt = obj->getProperty ("updatedAt").toString().trim();
            if (s.updatedAt.isEmpty())
                s.updatedAt = f.getLastModificationTime().toISO8601 (true);
            out.push_back (std::move (s));
        }
    }
    std::sort (out.begin(), out.end(), [] (const JamSetSummary& a, const JamSetSummary& b)
    {
        if (a.favourite != b.favourite)
            return a.favourite;
        if (a.updatedAt != b.updatedAt)
            return a.updatedAt > b.updatedAt;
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
    const bool isNewSet = doc.id.trim().isEmpty();
    juce::String id = sanitiseId (isNewSet ? cleanName : doc.id);
    if (id.isEmpty())
        id = "jam-" + juce::String (juce::Time::currentTimeMillis());

    if (isNewSet)
    {
        // Saving as new must never clobber an existing set: suffix -2, -3, ...
        const juce::String baseId = id;
        int suffix = 2;
        while (fileForId (id).existsAsFile())
        {
            id = baseId + "-" + juce::String (suffix);
            ++suffix;
        }
    }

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
    obj->setProperty ("key", doc.key);
    obj->setProperty ("color", doc.color);
    obj->setProperty ("tags", doc.tags);
    obj->setProperty ("comments", doc.comments);
    obj->setProperty ("favourite", doc.favourite);
    obj->setProperty ("updatedAt", juce::Time::getCurrentTime().toISO8601 (true));
    obj->setProperty ("sequencer", doc.sequencerState);
    juce::Array<juce::var> barsArr;
    for (int b : doc.loopLaneBars)
        barsArr.add (b);
    obj->setProperty ("loopLaneBars", juce::var (barsArr));

    juce::Array<juce::var> laneNamesArr;
    for (const auto& laneName : doc.loopLaneNames)
        laneNamesArr.add (laneName);
    obj->setProperty ("loopLaneNames", juce::var (laneNamesArr));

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
    outDoc.key = obj->getProperty ("key").toString();
    outDoc.color = obj->getProperty ("color").toString();
    outDoc.tags = obj->getProperty ("tags").toString();
    outDoc.comments = obj->getProperty ("comments").toString();
    outDoc.favourite = static_cast<bool> (obj->getProperty ("favourite"));
    outDoc.updatedAt = obj->getProperty ("updatedAt").toString().trim();
    if (outDoc.updatedAt.isEmpty())
        outDoc.updatedAt = file.getLastModificationTime().toISO8601 (true);
    outDoc.sequencerState = obj->getProperty ("sequencer");
    outDoc.loopLaneBars = { 4, 4, 4, 4 };
    if (auto* arr = obj->getProperty ("loopLaneBars").getArray())
    {
        for (int i = 0; i < juce::jmin (4, arr->size()); ++i)
            outDoc.loopLaneBars[static_cast<size_t> (i)] = juce::jlimit (1, 16, static_cast<int> ((*arr)[i]));
    }

    // Backward-compatible: sets saved before custom lane names existed have
    // no "loopLaneNames" property and keep the defaults above.
    outDoc.loopLaneNames = { "Bass", "Guitar", "Lead", "Texture" };
    if (auto* arr = obj->getProperty ("loopLaneNames").getArray())
    {
        for (int i = 0; i < juce::jmin (4, arr->size()); ++i)
        {
            const auto laneName = (*arr)[i].toString().trim().substring (0, 32);
            if (laneName.isNotEmpty())
                outDoc.loopLaneNames[static_cast<size_t> (i)] = laneName;
        }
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

bool JamSetStore::updateSetMeta (const juce::String& id, const juce::String& name,
                                 const juce::String& key, const juce::String& color,
                                 const juce::String& tags, const juce::String& comments,
                                 bool favourite, juce::String& outError) const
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

    // Only metadata fields change; bpm / sequencer / loopLaneBars /
    // loopLaneNames (and any other preserved properties on the parsed
    // object) are written back as-is.
    if (name.trim().isNotEmpty())
        obj->setProperty ("name", name.trim().substring (0, 64));
    obj->setProperty ("key", key);
    obj->setProperty ("color", color);
    obj->setProperty ("tags", tags);
    obj->setProperty ("comments", comments);
    obj->setProperty ("favourite", favourite);
    obj->setProperty ("updatedAt", juce::Time::getCurrentTime().toISO8601 (true));

    juce::TemporaryFile tmp (file);
    if (! tmp.getFile().replaceWithText (juce::JSON::toString (juce::var (obj), true))
        || ! tmp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not write jam set file.";
        return false;
    }

    return true;
}
