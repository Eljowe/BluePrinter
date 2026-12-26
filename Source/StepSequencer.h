#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>

// Pure-logic 4-lane, 16-to-64-step MIDI sequencer (0073) for Jam Mode.
// Drives either hosted VST3 chains (TargetKind::Chain) or external MIDI
// hardware channels (TargetKind::MidiOut, Ch 1..16).
//
// Audio-thread contract:
//  - Fixed-size arrays throughout; zero heap allocations in advanceBlock().
//  - Message-thread edits mutate `live` under `lock` and bump `editVersion`;
//    the audio thread refreshes its private `audioSnapshot` with `tryEnter()`,
//    falling back to the previous snapshot on contention.
//  - Active note tracking guarantees every Note-On receives a matching
//    Note-Off when its gate expires, when a lane is muted, or on stop/reset.
class StepSequencer
{
public:
    static constexpr int maxLanes               = 8;
    static constexpr int maxPatterns            = 4; // A, B, C, D
    static constexpr int maxSteps               = 64; // up to 4 bars of 16th notes
    static constexpr int maxPolyNotesPerPattern = 128;
    static constexpr int maxActivePolyNotes     = 64;

    enum class LaneMode : int
    {
        Drum    = 0, // fixed trigger note per lane (or per-step override)
        Melodic = 1  // per-step pitch + accent
    };

    enum class TargetKind : int
    {
        Chain   = 0,
        MidiOut = 1
    };

    struct Step
    {
        bool  active       = false;
        int   note         = 36;    // MIDI note 0..127 (default C1 kick)
        int   velocity     = 100;   // 1..127
        bool  accent       = false; // boosts velocity to 127
        float gateFraction = 0.5f;  // 0.1..0.95 of one 16th step
    };

    struct PolyNote
    {
        bool active      = false;
        int  step        = 0;   // 0..maxSteps-1
        int  note        = 60;  // 0..127
        int  lengthSteps = 1;   // 1..maxSteps
        int  velocity    = 100; // 1..127
    };

    struct Pattern
    {
        int lengthSteps = 16; // 16, 32, 48, or 64
        std::array<Step, maxSteps> steps {};
        std::array<PolyNote, maxPolyNotesPerPattern> polyNotes {};
    };

    struct Lane
    {
        juce::String name;
        LaneMode     mode          = LaneMode::Drum;
        TargetKind   targetKind    = TargetKind::Chain;
        juce::String targetChainId;
        int          midiChannel   = 1;   // 1..16
        int          defaultNote   = 36;  // used by Drum mode / generators
        bool         muted         = false;
        std::array<Pattern, maxPatterns> patterns {};
    };

    // Emitted from advanceBlock() with sample-accurate offset inside the block.
    struct NoteEvent
    {
        int        laneIndex     = 0;
        TargetKind targetKind    = TargetKind::Chain;
        int        midiChannel   = 1;
        int        note          = 36;
        int        velocity      = 100;
        bool       isNoteOn      = true;
        int        sampleOffset  = 0;
    };

    using EventCallback = std::function<void (const NoteEvent&, const juce::String& targetChainId)>;

    StepSequencer();

    // Playback transport (audio-thread safe).
    void setRunning (bool shouldRun);
    bool isRunning() const { return running.load (std::memory_order_acquire); }
    void resetPhase();

    // Pattern selection (0..3 = A..D). queuePattern() switches cleanly at the
    // next bar downbeat (step % 16 == 0) while running, or immediately when stopped.
    void selectPatternImmediate (int patternIndex);
    void queuePattern (int patternIndex);
    int  getActivePattern() const { return activePattern.load (std::memory_order_acquire); }
    int  getQueuedPattern() const { return queuedPattern.load (std::memory_order_acquire); }
    int  getCurrentStep()   const { return currentStep.load (std::memory_order_acquire); }

    // Pattern chaining (A -> B -> C -> D auto-advance): while enabled, each
    // pattern plays for its chainBars count (0 = skip, 1..16 = bars) and then
    // advances to the next enabled pattern, wrapping around. A manually
    // queued pattern takes precedence at the next bar and restarts the count.
    void setPatternChainEnabled (bool enabled);
    bool isPatternChainEnabled() const { return chainEnabled.load (std::memory_order_acquire); }
    void setPatternChainBars (int patternIndex, int bars); // clamped 0..16
    int  getPatternChainBars (int patternIndex) const;

    // Message-thread mutators.
    void setLaneConfig (int laneIndex,
                        const juce::String& name,
                        LaneMode mode,
                        TargetKind targetKind,
                        const juce::String& targetChainId,
                        int midiChannel,
                        int defaultNote);
    void setLaneMuted (int laneIndex, bool muted);
    int  addLane (int cloneFromLane = -1);
    bool removeLane (int laneIndex);
    int  getNumLanes() const;
    void setPatternLength (int laneIndex, int patternIndex, int lengthSteps);
    void setStep (int laneIndex, int patternIndex, int stepIndex, const Step& step);
    void toggleStep (int laneIndex, int patternIndex, int stepIndex);
    // Toggle a polyphonic Piano Roll note at (step, note). Returns true if added,
    // false if removed.
    bool togglePolyNote (int laneIndex, int patternIndex, int stepIndex,
                         int note, int lengthSteps = 1, int velocity = 100);
    // Insert or update a polyphonic note's exact length (1..maxSteps) for
    // Piano Roll drag-to-draw / drag-to-resize.
    bool setPolyNote (int laneIndex, int patternIndex, int stepIndex,
                      int note, int lengthSteps, int velocity = 100);
    void clearPattern (int laneIndex, int patternIndex);
    // Shift every active step/poly note in the pattern by `semitones`,
    // clamped to [0, 127]. Returns false for an out-of-range lane/pattern.
    bool transposePattern (int laneIndex, int patternIndex, int semitones);
    // Copy all 16 steps and every poly note starting in `srcBar` into
    // `dstBar` (0..3), replacing dstBar's contents and expanding the
    // pattern length when dstBar lies beyond it. Returns false for an
    // out-of-range lane/pattern/bar.
    bool copyBar (int laneIndex, int patternIndex, int srcBar, int dstBar);

    // Live MIDI keyboard overdub recording (0077). -1 = disarmed.
    void setRecordArmedLane (int laneIndex);
    int  getRecordArmedLane() const { return recordArmedLane.load (std::memory_order_acquire); }

    // Audio thread: quantize incoming MIDI keyboard notes into a lock-free ring
    // whenever a lane is record-armed and the sequencer is running.
    void captureLiveMidi (const juce::MidiBuffer& incomingMidi,
                          int64_t blockStartSample,
                          int numSamples,
                          double sampleRate,
                          double bpm);

    // Message thread: commit any captured live keyboard notes into `live`.
    // Returns true if at least one note was added.
    bool drainRecordedNotes();

    // 1-click techno pattern generators (message thread).
    void fillFourOnFloor (int laneIndex, int patternIndex, int note = -1);
    void fillOffbeatHats (int laneIndex, int patternIndex, int note = -1);
    void fillRollingBass (int laneIndex, int patternIndex, int rootNote = 36);
    void fillEuclidean   (int laneIndex, int patternIndex, int pulses, int steps = 16,
                          int rotation = 0, int note = -1);

    // Read-only state inspection (message thread).
    Lane getLaneCopy (int laneIndex) const;

    // Sample-accurate audio-thread advance. `blockStartSample` is the running
    // master clock position in samples (monotonic while running).
    void advanceBlock (int64_t blockStartSample,
                       int numSamples,
                       double sampleRate,
                       double bpm,
                       const EventCallback& onEvent);

    // Flush any sounding notes immediately (e.g. when stopping clock).
    void flushActiveNotes (const EventCallback& onEvent);

    // Queue a one-shot note audition (~120 ms gate) on `laneIndex` so the user
    // can preview sounds on a VST3 chain or MIDI Out device even while the
    // sequencer clock is stopped. Lock-free audio-thread consumption.
    void triggerPreviewNote (int laneIndex, int note, int velocity = 110);
    void processPreview (int numSamples, double sampleRate, const EventCallback& onEvent);

    // JSON persistence (message thread).
    juce::var toVar() const;
    void fromVar (const juce::var& v);

private:
    struct StateSnapshot
    {
        int numLanes = 4;
        std::array<Lane, maxLanes> lanes {};
    };

    struct ActiveNote
    {
        bool       sounding       = false;
        int        laneIndex      = 0;
        int        note           = 0;
        int        midiChannel    = 1;
        TargetKind targetKind     = TargetKind::Chain;
        int64_t    offSample      = 0;
    };

    struct HeldRecNote
    {
        bool    held      = false;
        int     note      = 0;
        int     velocity  = 100;
        int     laneIndex = 0;
        int     pattern   = 0;
        int64_t startStep = 0;
    };

    struct RecordedNote
    {
        int laneIndex   = 0;
        int pattern     = 0;
        int step        = 0;
        int note        = 60;
        int lengthSteps = 1;
        int velocity    = 100;
    };

    void initDefaults();
    void refreshAudioSnapshotIfNeeded();
    void registerActiveNote (int laneIndex, TargetKind targetKind, int midiChannel,
                             int note, int64_t offSample, const EventCallback& onEvent,
                             int offset);

    mutable juce::CriticalSection lock;
    StateSnapshot live;
    std::atomic<uint64_t> editVersion { 1 };

    // Audio-thread only state.
    StateSnapshot audioSnapshot;
    uint64_t audioSnapshotVersion = 0;
    int64_t  lastStepIndex        = -1;
    std::array<ActiveNote, maxActivePolyNotes> activeNotes {};
    std::array<HeldRecNote, 16> heldRecNotes {};

    // Lock-free SPSC ring for live MIDI keyboard -> message thread commit.
    static constexpr int recRingCapacity = 64;
    static constexpr uint32_t recRingMask = static_cast<uint32_t> (recRingCapacity - 1);
    std::array<RecordedNote, recRingCapacity> recRing {};
    std::atomic<uint32_t> recWriteIdx { 0 };
    std::atomic<uint32_t> recReadIdx  { 0 };

    std::atomic<bool> running           { false };
    std::atomic<bool> phaseResetPending { false };
    std::atomic<int>  activePattern     { 0 };
    std::atomic<int>  queuedPattern     { -1 };
    std::atomic<int>  currentStep       { 0 };
    std::atomic<int>  recordArmedLane   { -1 };

    // Pattern-chain state. chainBarCounter is audio-thread only: reset in
    // resetPhase() (and again on the audio thread when the pending phase
    // reset is consumed) and whenever a pattern switch happens in
    // advanceBlock().
    std::atomic<bool> chainEnabled { false };
    std::array<std::atomic<int>, maxPatterns> chainBars {{ 2, 2, 0, 0 }};
    int chainBarCounter = 0;

    // Lock-free one-shot note audition mailbox:
    // packed = (1 << 24) | (lane << 16) | (note << 8) | velocity
    std::atomic<uint32_t> pendingPreview { 0u };
    struct ActivePreview
    {
        bool       sounding         = false;
        int        laneIndex        = 0;
        int        note             = 36;
        int        midiChannel      = 1;
        TargetKind targetKind       = TargetKind::Chain;
        int        remainingSamples = 0;
    };
    ActivePreview activePreview;
};

// Persisted Jam Set document (BPM + sequencer state + loop lane bar lengths)
// stored as individual JSON files under `%APPDATA%/Retrokielto/jam-sets/`.
struct JamSetSummary
{
    juce::String id;
    juce::String name;
    double       bpm = 124.0;
    juce::String key;          // e.g. "A minor", "C major"
    juce::String color;        // palette key ("red", "blue", ...) or ""
    juce::String tags;         // comma-separated tags, e.g. "acid, 128, live"
    juce::String comments;     // freeform notes
    bool         favourite = false;
    juce::String updatedAt;    // ISO-8601
};

struct JamSetDocument
{
    juce::String id;
    juce::String name;
    double       bpm = 124.0;
    juce::String key;
    juce::String color;
    juce::String tags;
    juce::String comments;
    bool         favourite = false;
    juce::String updatedAt;    // ISO-8601, set by saveSet/updateSetMeta
    juce::var    sequencerState;
    std::array<int, 4> loopLaneBars { 4, 4, 4, 4 };
    std::array<juce::String, 4> loopLaneNames { "Bass", "Guitar", "Lead", "Texture" };
};

class JamSetStore
{
public:
    explicit JamSetStore (juce::File directory = {});

    void setDirectory (const juce::File& dir) { folder = dir; }
    juce::File getDirectory() const { return folder; }

    std::vector<JamSetSummary> listSets() const;
    bool saveSet (const JamSetDocument& doc, juce::String& outId, juce::String& outError) const;
    bool loadSet (const juce::String& id, JamSetDocument& outDoc, juce::String& outError) const;
    bool deleteSet (const juce::String& id) const;
    // Inline metadata edit: updates only name/key/color/tags/comments/
    // favourite (+ updatedAt) on disk, preserving bpm, sequencer state,
    // loopLaneBars and loopLaneNames. Writes atomically via TemporaryFile.
    bool updateSetMeta (const juce::String& id, const juce::String& name,
                        const juce::String& key, const juce::String& color,
                        const juce::String& tags, const juce::String& comments,
                        bool favourite, juce::String& outError) const;

    static juce::String sanitiseId (const juce::String& raw);

private:
    juce::File fileForId (const juce::String& id) const;
    juce::File folder;
};
