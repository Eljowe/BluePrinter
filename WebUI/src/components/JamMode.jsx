import { useEffect, useMemo, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { LevelMeter } from "./LevelMeter";
import { Tuner } from "./Tuner";
import { IconMoon, IconSun } from "./icons";

const PATTERN_LABELS = ["A", "B", "C", "D"];
const LOOP_STATE_LABELS = ["EMPTY", "ARMED", "REC", "PLAY", "DUB", "STOP"];
const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

const ROLL_SCALES = [
  { id: "off",            label: "Scale: Off",       intervals: [] },
  { id: "minor",          label: "Natural Minor",    intervals: [0, 2, 3, 5, 7, 8, 10] },
  { id: "major",          label: "Major",            intervals: [0, 2, 4, 5, 7, 9, 11] },
  { id: "dorian",         label: "Dorian",           intervals: [0, 2, 3, 5, 7, 9, 10] },
  { id: "phrygian",       label: "Phrygian",         intervals: [0, 1, 3, 5, 7, 8, 10] },
  { id: "harmonicMinor",  label: "Harmonic Minor",   intervals: [0, 2, 3, 5, 7, 8, 11] },
  { id: "minorPent",      label: "Minor Pentatonic", intervals: [0, 3, 5, 7, 10] },
  { id: "majorPent",      label: "Major Pentatonic", intervals: [0, 2, 4, 7, 9] },
  { id: "blues",          label: "Blues",            intervals: [0, 3, 5, 6, 7, 10] },
];

// Standard General MIDI drum note hints (many drum VSTs like PLAY / Kontakt /
// Battery follow or cluster around these octaves).
const GM_DRUM_HINTS = {
  35: "Kick 2",
  36: "Kick",
  37: "Rim",
  38: "Snare",
  39: "Clap",
  40: "E-Snare",
  41: "Lo Tom",
  42: "Cl Hat",
  43: "Fl Tom",
  44: "Pd Hat",
  45: "Mid Tom",
  46: "Op Hat",
  47: "Hi-Mid",
  48: "Hi Tom",
  49: "Crash",
  50: "Hi Tom",
  51: "Ride",
  52: "China",
  53: "Bell",
  54: "Tamb",
  55: "Splash",
  56: "Cowbell",
  57: "Crash 2",
  60: "Hi Bongo",
  61: "Lo Bongo",
  62: "Conga",
  64: "Lo Conga",
};

const SOUND_FINDER_BANKS = [
  { label: "C0–B1", start: 12 },
  { label: "C1–B2 (Drums)", start: 24 },
  { label: "C2–B3", start: 36 },
  { label: "C3–B4", start: 48 },
  { label: "C4–B5", start: 60 },
  { label: "C5–B6", start: 72 },
];

function formatMidiNote(n) {
  const clamped = Math.max(0, Math.min(127, Number(n) || 36));
  const octave = Math.floor(clamped / 12) - 1;
  return `${NOTE_NAMES[clamped % 12]}${octave}`;
}

function isEditableTarget(el) {
  if (!el) return false;
  const tag = el.tagName;
  return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || el.isContentEditable;
}

function JamMidiPill({ action, bindings, learnAction, showLearn }) {
  const binding = bindings.find((b) => b.action === action);
  const learning = learnAction === action;
  if (!showLearn) {
    return binding ? <span className="stage-midi-badge">{binding.label}</span> : null;
  }
  return (
    <span className="stage-midi-controls" onClick={(e) => e.stopPropagation()}>
      {binding ? (
        <>
          <span className="stage-midi-badge">{binding.label}</span>
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => emit(FRONTEND_EVENTS.liveMidiClearBinding, { action })}
            title="Clear MIDI binding"
          >
            ×
          </button>
        </>
      ) : null}
      <button
        type="button"
        className={`stage-mini-btn ${learning ? "is-learning" : ""}`}
        onClick={() => {
          if (learning) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
          else emit(FRONTEND_EVENTS.liveMidiLearnStart, { action });
        }}
      >
        {learning ? "Press…" : "Learn"}
      </button>
    </span>
  );
}

function LaneNameInput({ value, onCommit }) {
  const [draft, setDraft] = useState(value);
  useEffect(() => {
    setDraft(value);
  }, [value]);

  const commit = () => {
    const trimmed = draft.trim();
    if (trimmed && trimmed !== value) onCommit(trimmed);
    else setDraft(value);
  };

  return (
    <input
      type="text"
      className="jam-lane-name-input"
      value={draft}
      maxLength={24}
      onChange={(e) => setDraft(e.target.value)}
      onBlur={commit}
      onKeyDown={(e) => {
        if (e.key === "Enter") e.currentTarget.blur();
        if (e.key === "Escape") {
          setDraft(value);
          e.currentTarget.blur();
        }
      }}
      title="Click to rename this row"
      aria-label="Sequencer lane name"
    />
  );
}

export function JamMode({
  iconUrl,
  jamState,
  transport,
  theme,
  onToggleTheme,
  tunerOpen,
  onToggleTuner,
  onCloseTuner,
  onTunerReferenceChange,
  onTunerMonitorMuteChange,
  onBpmChange,
  onTapTempo,
  onResetClip,
  onSwitchWorkspace,
}) {
  const [stepPage, setStepPage] = useState(0); // 0..3 (16 steps per page)
  const [showLearn, setShowLearn] = useState(false);
  const [showSets, setShowSets] = useState(false);
  const [setNameDraft, setSetNameDraft] = useState("");
  const [confirmDeleteSetId, setConfirmDeleteSetId] = useState("");
  const [soundFinderLane, setSoundFinderLane] = useState(null);
  const [soundFinderBank, setSoundFinderBank] = useState(2); // C2–B3 (starts at 36)
  const [pianoRollLane, setPianoRollLane] = useState(null);
  const [pianoRollBaseNote, setPianoRollBaseNote] = useState(48); // C3..B4 (2 octaves)
  const [pianoRollBrushLen, setPianoRollBrushLen] = useState(2);  // default 2 steps (8th note)
  const [rollRootPc, setRollRootPc] = useState(0);                // 0=C .. 11=B
  const [rollScaleId, setRollScaleId] = useState("minor");        // default Natural Minor
  // Active drag state for drawing or extending/shortening a note in the Piano Roll:
  // { lane, pattern, note, startStep, curLen, mode: "draw" | "resize", moved: boolean }
  const [rollDrag, setRollDrag] = useState(null);

  const rollScaleSet = useMemo(() => {
    const def = ROLL_SCALES.find((s) => s.id === rollScaleId);
    if (!def || def.intervals.length === 0) return null;
    return new Set(def.intervals.map((iv) => (rollRootPc + iv) % 12));
  }, [rollRootPc, rollScaleId]);

  useEffect(() => {
    if (!rollDrag) return undefined;
    const onUp = () => {
      if (rollDrag.mode === "resize") {
        if (!rollDrag.moved && rollDrag.clickedStart) {
          // Plain click on note start -> delete note
          emit(FRONTEND_EVENTS.jamTogglePolyNote, {
            lane: rollDrag.lane,
            pattern: rollDrag.pattern,
            step: rollDrag.startStep,
            note: rollDrag.note,
          });
        } else {
          // Dragged (or clicked tail) -> commit new length
          emit(FRONTEND_EVENTS.jamSetPolyNote, {
            lane: rollDrag.lane,
            pattern: rollDrag.pattern,
            step: rollDrag.startStep,
            note: rollDrag.note,
            lengthSteps: rollDrag.curLen,
            velocity: 105,
          });
        }
      } else {
        // Drawing a new note: if dragged, use dragged length; if plain click, use brush len
        const finalLen = rollDrag.moved ? rollDrag.curLen : pianoRollBrushLen;
        emit(FRONTEND_EVENTS.jamSetPolyNote, {
          lane: rollDrag.lane,
          pattern: rollDrag.pattern,
          step: rollDrag.startStep,
          note: rollDrag.note,
          lengthSteps: finalLen,
          velocity: 105,
        });
        emit(FRONTEND_EVENTS.jamPreviewNote, {
          lane: rollDrag.lane,
          note: rollDrag.note,
          velocity: 105,
        });
      }
      setRollDrag(null);
    };
    window.addEventListener("pointerup", onUp);
    window.addEventListener("pointercancel", onUp);
    return () => {
      window.removeEventListener("pointerup", onUp);
      window.removeEventListener("pointercancel", onUp);
    };
  }, [rollDrag, pianoRollBrushLen]);

  const running = Boolean(jamState?.running);
  const activePattern = Number(jamState?.activePattern ?? 0);
  const queuedPattern = Number(jamState?.queuedPattern ?? -1);
  const currentStep = Number(jamState?.currentStep ?? 0);
  const recordArmedLane = Number(jamState?.recordArmedLane ?? -1);
  const activeSetId = String(jamState?.activeSetId ?? "");
  const activeSetName = String(jamState?.activeSetName ?? "");
  const learnAction = String(jamState?.midiLearnAction ?? "");
  const bindings = Array.isArray(jamState?.midiBindings) ? jamState.midiBindings : [];
  const chains = Array.isArray(jamState?.chains) ? jamState.chains : [];
  const loopLanes = Array.isArray(jamState?.loopLanes) ? jamState.loopLanes : [];
  const sets = Array.isArray(jamState?.sets) ? jamState.sets : [];
  const seqLanes = Array.isArray(jamState?.sequencer?.lanes) ? jamState.sequencer.lanes : [];

  const chainLevels = useMemo(() => {
    const map = new Map();
    for (const c of Array.isArray(transport?.chainLevels) ? transport.chainLevels : []) {
      const key = c.chain ?? c.id;
      if (key) map.set(key, c);
    }
    return map;
  }, [transport?.chainLevels]);

  useEffect(() => {
    emit(FRONTEND_EVENTS.getJamState);
  }, []);

  useEffect(() => {
    const onKey = (e) => {
      if (e.defaultPrevented) return;
      if (e.key === "Escape") {
        if (learnAction) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
        else if (tunerOpen) onCloseTuner?.();
        else if (pianoRollLane !== null) setPianoRollLane(null);
        else if (soundFinderLane !== null) setSoundFinderLane(null);
        else if (showSets) setShowSets(false);
        return;
      }
      if (e.metaKey || e.ctrlKey || e.altKey) return;
      if (isEditableTarget(e.target) || isEditableTarget(document.activeElement)) return;

      if (e.key === " ") {
        e.preventDefault();
        emit(FRONTEND_EVENTS.jamSetRunning, { enabled: !running });
      } else if (e.key === "t" || e.key === "T") {
        e.preventDefault();
        onToggleTuner?.();
      } else if (e.key >= "1" && e.key <= "4") {
        e.preventDefault();
        emit(FRONTEND_EVENTS.jamLoopRecord, { lane: Number(e.key) - 1 });
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [running, learnAction, tunerOpen, pianoRollLane, soundFinderLane, showSets, onToggleTuner, onCloseTuner]);

  const updateLane = (laneIdx, lane, patch) => {
    emit(FRONTEND_EVENTS.jamSetLaneConfig, {
      lane: laneIdx,
      name: patch.name ?? lane.name,
      mode: patch.mode ?? lane.mode,
      targetKind: patch.targetKind ?? lane.targetKind,
      targetChainId: patch.targetChainId ?? lane.targetChainId,
      midiChannel: patch.midiChannel ?? lane.midiChannel,
      defaultNote: patch.defaultNote ?? lane.defaultNote,
    });
  };

  const selectAndPreviewNote = (laneIdx, lane, note) => {
    const clamped = Math.max(0, Math.min(127, Number(note) || 36));
    updateLane(laneIdx, lane, { defaultNote: clamped });
    emit(FRONTEND_EVENTS.jamPreviewNote, { lane: laneIdx, note: clamped, velocity: 112 });
  };

  const bpmDisplay = Math.round(Number(transport?.bpm ?? 124));
  const pageStart = stepPage * 16;

  return (
    <main className="app daw-shell jam-shell">
      <header className="daw-topbar jam-topbar">
        <div className="daw-topbar-left">
          <div className="app-brand">
            <img src={iconUrl} alt="BluePrinter logo" className="app-logo" />
            <div className="app-brand-text">
              <h1>BluePrinter</h1>
            </div>
          </div>

          <div className="workspace-mode-switch" role="group" aria-label="Workspace mode">
            <button
              type="button"
              className="workspace-mode-btn"
              aria-pressed="false"
              onClick={() => onSwitchWorkspace("studio")}
            >
              Studio
            </button>
            <button
              type="button"
              className="workspace-mode-btn is-active"
              aria-pressed="true"
            >
              Jam
            </button>
            <button
              type="button"
              className="workspace-mode-btn"
              aria-pressed="false"
              onClick={() => onSwitchWorkspace("stage")}
            >
              Stage
            </button>
          </div>
        </div>

        <div className="jam-clock-bar">
          <button
            type="button"
            className={`jam-play-btn ${running ? "is-running" : ""}`}
            onClick={() => emit(FRONTEND_EVENTS.jamSetRunning, { enabled: !running })}
            title="Start/Stop Master MIDI Clock + Sequencer + Synced Looper (Space)"
          >
            {running ? "■ STOP" : "▶ START"}
          </button>
          <JamMidiPill action="jam:clock" bindings={bindings} learnAction={learnAction} showLearn={showLearn} />

          <div className="jam-bpm-box">
            <input
              type="number"
              className="jam-bpm-input"
              min={40}
              max={240}
              value={bpmDisplay}
              onChange={(e) => {
                const v = Number(e.target.value);
                if (Number.isFinite(v) && v >= 40 && v <= 240) onBpmChange?.(v);
              }}
              aria-label="Jam BPM"
            />
            <span className="stage-bpm-unit">BPM</span>
            <button type="button" className="stage-mini-btn" onClick={onTapTempo} title="Tap tempo">
              Tap
            </button>
          </div>

          <div className="jam-beat-leds" aria-hidden="true" title="Current beat">
            {[0, 1, 2, 3].map((b) => (
              <span
                key={b}
                className={`jam-beat-led ${running && Math.floor((currentStep % 16) / 4) === b ? "is-lit" : ""}`}
              />
            ))}
          </div>
        </div>

        <div className="daw-topbar-right stage-status-cluster">
          <div className="stage-meters">
            <div className="stage-meter-cell">
              <span className="stage-meter-lbl">IN</span>
              <LevelMeter
                label="IN"
                level={Number(transport?.inputLevel ?? 0)}
                peak={Number(transport?.inputPeak ?? 0)}
                clipped={Boolean(transport?.inputClipped)}
                onResetClip={() => onResetClip?.("input")}
              />
            </div>
            <div className="stage-meter-cell">
              <span className="stage-meter-lbl">OUT</span>
              <LevelMeter
                label="OUT"
                level={Number(transport?.outputLevel ?? 0)}
                peak={Number(transport?.outputPeak ?? 0)}
                clipped={Boolean(transport?.outputClipped)}
                onResetClip={() => onResetClip?.("output")}
              />
            </div>
          </div>

          <button
            type="button"
            className="header-tool"
            onClick={() => emit(FRONTEND_EVENTS.jamBounceToLibrary, { name: activeSetName || "Jam Bounce" })}
            title="Bounce active guitar/bass jam loops to the Snippet Library"
          >
            Bounce
          </button>

          <button
            type="button"
            className={`header-tool ${showSets ? "is-open" : ""}`}
            onClick={() => setShowSets((v) => !v)}
            aria-pressed={showSets}
          >
            Sets
          </button>

          <button
            type="button"
            className={`header-tool ${showLearn ? "is-open" : ""}`}
            onClick={() => {
              if (showLearn && learnAction) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
              setShowLearn((v) => !v);
            }}
            aria-pressed={showLearn}
            title="Show MIDI Footswitch / Controller Learn controls"
          >
            MIDI
          </button>

          <div className="stage-tuner-wrap">
            <button
              type="button"
              className={`header-tool ${tunerOpen ? "is-open" : ""}`}
              onClick={onToggleTuner}
              aria-expanded={tunerOpen}
              title="Toggle tuner (T)"
            >
              Tuner
            </button>
            {tunerOpen ? (
              <Tuner
                transport={transport}
                onReferenceChange={onTunerReferenceChange}
                onMonitorMuteChange={onTunerMonitorMuteChange}
                onClose={onCloseTuner}
              />
            ) : null}
          </div>

          <button
            type="button"
            className="header-tool theme-toggle-btn"
            onClick={onToggleTheme}
            aria-label={theme === "dark" ? "Switch to light mode" : "Switch to dark mode"}
            aria-pressed={theme === "dark"}
          >
            {theme === "dark" ? <IconSun size={13} /> : <IconMoon size={13} />}
          </button>
        </div>
      </header>

      <div className="jam-body">
        {/* Optional Jam Sets Drawer */}
        {showSets ? (
          <section className="stage-band jam-sets-band" aria-label="Jam Sets">
            <div className="bp-section-head stage-band-head">
              <span className="section-index" aria-hidden="true">00</span>
              <h2 className="bp-section-title">Jam Sets</h2>
            </div>
            <div className="stage-rig-save-row">
              <input
                type="text"
                placeholder={activeSetName ? `Set name (default: ${activeSetName})` : "New Jam Set name…"}
                value={setNameDraft}
                onChange={(e) => setSetNameDraft(e.target.value)}
                maxLength={64}
              />
              <button
                type="button"
                className="btn btn-primary btn-sm"
                onClick={() => {
                  const name = setNameDraft.trim() || activeSetName || "Jam Set";
                  emit(FRONTEND_EVENTS.jamSaveSet, { name, id: activeSetId });
                  setSetNameDraft("");
                }}
              >
                Save Set
              </button>
            </div>
            {sets.length > 0 ? (
              <div className="stage-rig-list">
                {sets.map((s) => (
                  <div key={s.id} className={`stage-rig-item ${s.id === activeSetId ? "is-active" : ""}`}>
                    <span className="stage-rig-item-label">
                      <strong>{s.name}</strong>
                      <span className="stage-rig-item-counts">{Math.round(s.bpm)} BPM</span>
                    </span>
                    <span className="stage-rig-item-actions">
                      <button
                        type="button"
                        className="stage-mini-btn"
                        onClick={() => emit(FRONTEND_EVENTS.jamLoadSet, { id: s.id })}
                      >
                        Load
                      </button>
                      {confirmDeleteSetId === s.id ? (
                        <button
                          type="button"
                          className="stage-mini-btn is-danger is-confirm"
                          onClick={() => {
                            setConfirmDeleteSetId("");
                            emit(FRONTEND_EVENTS.jamDeleteSet, { id: s.id });
                          }}
                        >
                          Confirm?
                        </button>
                      ) : (
                        <button
                          type="button"
                          className="stage-mini-btn is-danger"
                          onClick={() => setConfirmDeleteSetId(s.id)}
                        >
                          Delete
                        </button>
                      )}
                    </span>
                  </div>
                ))}
              </div>
            ) : (
              <p className="stage-empty-hint">No saved Jam Sets yet.</p>
            )}
          </section>
        ) : null}

        {/* 01 · Instruments (Unified with FX Chains) */}
        <section className="stage-band" aria-label="Instruments">
          <div className="bp-section-head stage-band-head">
            <span className="section-index" aria-hidden="true">01</span>
            <h2 className="bp-section-title">Instruments</h2>
            <span className="stage-rig-meta">Unified with Studio FX Chains — instant mute-drops</span>
          </div>
          {chains.length === 0 ? (
            <p className="stage-empty-hint">
              No FX chains configured yet — switch to Studio to add hardware or VST3 chains.
            </p>
          ) : (
            <div className="jam-instruments-row">
              {chains.map((c) => {
                const lvl = chainLevels.get(c.id);
                const meterPct = Math.min(100, Math.round(Math.sqrt(Number(lvl?.level ?? 0)) * 100));
                return (
                  <div key={c.id} className={`jam-inst-strip ${c.muted ? "is-muted" : ""}`}>
                    <div className="jam-inst-head">
                      <span className="stage-chain-name">{c.name}</span>
                      <span className="stage-chain-flags">{c.wantsMidi ? "MIDI" : "AUDIO"}</span>
                    </div>
                    <div className="stage-chain-meter-track">
                      <div className="stage-chain-meter-fill" style={{ width: `${meterPct}%` }} />
                    </div>
                    <div className="jam-inst-controls">
                      <button
                        type="button"
                        className={`stage-mini-btn ${c.muted ? "is-danger is-confirm" : ""}`}
                        onClick={() => emit(FRONTEND_EVENTS.setChainMute, { chain: c.id, muted: !c.muted })}
                        title="Instant hard mute"
                      >
                        {c.muted ? "MUTED" : "MUTE"}
                      </button>
                      <input
                        type="range"
                        className="jam-vol-slider"
                        min={-48}
                        max={6}
                        step={0.5}
                        value={Math.max(-48, Math.min(6, Number(c.volumeDb ?? 0)))}
                        onChange={(e) => emit(FRONTEND_EVENTS.setChainVolume, {
                          chain: c.id,
                          volume: Number(e.target.value),
                        })}
                        aria-label={`${c.name} volume`}
                      />
                      <JamMidiPill
                        action={`jam:chainMute:${c.id}`}
                        bindings={bindings}
                        learnAction={learnAction}
                        showLearn={showLearn}
                      />
                    </div>
                  </div>
                );
              })}
            </div>
          )}
        </section>

        {/* 02 · Step Sequencer (up to 8 dynamic lanes + Sound Finder) */}
        <section className="stage-band" aria-label="Step Sequencer">
          <div className="bp-section-head stage-band-head">
            <span className="section-index" aria-hidden="true">02</span>
            <h2 className="bp-section-title">Sequencer</h2>

            <div className="jam-seq-toolbar">
              <div className="jam-pattern-group" role="group" aria-label="Pattern bank">
                {PATTERN_LABELS.map((lbl, idx) => (
                  <span key={lbl} className="jam-pattern-slot">
                    <button
                      type="button"
                      className={`stage-mini-btn ${activePattern === idx ? "is-learning" : ""} ${queuedPattern === idx ? "is-queued" : ""}`}
                      onClick={() => emit(FRONTEND_EVENTS.jamQueuePattern, { pattern: idx })}
                      title={`Pattern ${lbl} (queues to next bar while running)`}
                    >
                      {lbl}
                    </button>
                    <JamMidiPill
                      action={`jam:pattern:${idx}`}
                      bindings={bindings}
                      learnAction={learnAction}
                      showLearn={showLearn}
                    />
                  </span>
                ))}
              </div>

              <div className="jam-page-group" role="group" aria-label="Bar page">
                {[0, 1, 2, 3].map((p) => (
                  <button
                    key={p}
                    type="button"
                    className={`stage-mini-btn ${stepPage === p ? "is-learning" : ""}`}
                    onClick={() => setStepPage(p)}
                  >
                    Bar {p + 1}
                  </button>
                ))}
              </div>

              {seqLanes.length < 8 ? (
                <button
                  type="button"
                  className="stage-mini-btn"
                  onClick={() => emit(FRONTEND_EVENTS.jamAddLane, { cloneFrom: -1 })}
                  title="Add a new sequencer row (up to 8)"
                >
                  + Row
                </button>
              ) : null}
            </div>
          </div>

          <div className="jam-seq-lanes">
            {seqLanes.map((lane, laneIdx) => {
              const pat = lane.patterns?.[activePattern] ?? { lengthSteps: 16, steps: [] };
              const steps = Array.isArray(pat.steps) ? pat.steps : [];
              const targetVal = lane.targetKind === "midiOut"
                ? `midi:${lane.midiChannel}`
                : `chain:${lane.targetChainId}`;
              const finderOpen = soundFinderLane === laneIdx;
              const rollOpen = pianoRollLane === laneIdx;
              const isRecArmed = recordArmedLane === laneIdx;
              const polyNotes = Array.isArray(pat.polyNotes) ? pat.polyNotes : [];
              const bankStart = SOUND_FINDER_BANKS[soundFinderBank]?.start ?? 36;

              return (
                <div key={laneIdx} className={`jam-seq-lane-wrap ${lane.muted ? "is-muted" : ""}`}>
                  <div className="jam-seq-lane">
                    <div className="jam-seq-lane-meta">
                      <button
                        type="button"
                        className={`stage-mini-btn ${lane.muted ? "is-danger is-confirm" : ""}`}
                        onClick={() => emit(FRONTEND_EVENTS.jamSetLaneMuted, {
                          lane: laneIdx,
                          muted: !lane.muted,
                        })}
                        title="Mute/unmute row"
                      >
                        {lane.muted ? "M" : "ON"}
                      </button>

                      <LaneNameInput
                        value={lane.name}
                        onCommit={(newName) => updateLane(laneIdx, lane, { name: newName })}
                      />

                      <select
                        className="jam-lane-select"
                        value={targetVal}
                        onChange={(e) => {
                          const val = e.target.value;
                          if (val.startsWith("midi:")) {
                            updateLane(laneIdx, lane, {
                              targetKind: "midiOut",
                              midiChannel: Number(val.slice(5)) || 1,
                            });
                          } else {
                            updateLane(laneIdx, lane, {
                              targetKind: "chain",
                              targetChainId: val.slice(6),
                            });
                          }
                        }}
                        aria-label={`${lane.name} target`}
                      >
                        {chains.map((c) => (
                          <option key={c.id} value={`chain:${c.id}`}>VST: {c.name}</option>
                        ))}
                        {Array.from({ length: 16 }, (_, ch) => ch + 1).map((ch) => (
                          <option key={ch} value={`midi:${ch}`}>MIDI Ch {ch}</option>
                        ))}
                      </select>

                      {/* Live Note Audition + Semitone Stepper + Sound Finder trigger */}
                      <div className="jam-note-stepper" title="Audition & pick sound note (click note to open Sound Finder)">
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamPreviewNote, {
                            lane: laneIdx, note: lane.defaultNote, velocity: 112,
                          })}
                          title={`Trigger ${formatMidiNote(lane.defaultNote)} now`}
                        >
                          ▶
                        </button>
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => selectAndPreviewNote(laneIdx, lane, Number(lane.defaultNote) - 1)}
                          title="Previous note (auditions immediately)"
                        >
                          −
                        </button>
                        <button
                          type="button"
                          className={`stage-mini-btn jam-note-btn ${finderOpen ? "is-learning" : ""}`}
                          onClick={() => setSoundFinderLane(finderOpen ? null : laneIdx)}
                          title="Open Sound Finder pad grid to audition all notes on this instrument"
                        >
                          {formatMidiNote(lane.defaultNote)}
                        </button>
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => selectAndPreviewNote(laneIdx, lane, Number(lane.defaultNote) + 1)}
                          title="Next note (auditions immediately)"
                        >
                          +
                        </button>
                      </div>

                      <button
                        type="button"
                        className={`stage-mini-btn ${isRecArmed ? "is-danger is-confirm" : ""}`}
                        onClick={() => emit(FRONTEND_EVENTS.jamSetRecordLane, {
                          lane: isRecArmed ? -1 : laneIdx,
                        })}
                        title={isRecArmed
                          ? "Armed: MIDI keyboard notes record live into this row — click to disarm"
                          : "Arm live MIDI keyboard overdub recording into this row"}
                      >
                        ● Rec
                      </button>

                      <button
                        type="button"
                        className={`stage-mini-btn ${rollOpen ? "is-learning" : ""}`}
                        onClick={() => {
                          if (!rollOpen) setSoundFinderLane(null);
                          setPianoRollLane(rollOpen ? null : laneIdx);
                        }}
                        title="Toggle polyphonic 2-octave Piano Roll for chords and melodies"
                      >
                        Roll{polyNotes.length > 0 ? ` (${polyNotes.length})` : ""}
                      </button>

                      <button
                        type="button"
                        className="stage-mini-btn"
                        onClick={() => updateLane(laneIdx, lane, {
                          mode: lane.mode === "melodic" ? "drum" : "melodic",
                        })}
                        title="Drum = single note per row; Melodic = per-step pitch"
                      >
                        {lane.mode === "melodic" ? "Mel" : "Drm"}
                      </button>

                      <select
                        className="jam-len-select"
                        value={Number(pat.lengthSteps) || 16}
                        onChange={(e) => emit(FRONTEND_EVENTS.jamSetPatternLength, {
                          lane: laneIdx,
                          pattern: activePattern,
                          lengthSteps: Number(e.target.value),
                        })}
                        title="Subsequence length in bars for this row"
                        aria-label={`${lane.name} length`}
                      >
                        <option value={16}>1b</option>
                        <option value={32}>2b</option>
                        <option value={48}>3b</option>
                        <option value={64}>4b</option>
                      </select>

                      <div className="jam-gen-btns">
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamGeneratePattern, {
                            lane: laneIdx, pattern: activePattern, kind: "fourOnFloor",
                          })}
                          title="Fill 4-on-the-floor kick"
                        >
                          4/4
                        </button>
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamGeneratePattern, {
                            lane: laneIdx, pattern: activePattern, kind: "offbeatHats",
                          })}
                          title="Fill offbeat techno hats"
                        >
                          Off
                        </button>
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamGeneratePattern, {
                            lane: laneIdx, pattern: activePattern, kind: "rollingBass", note: lane.defaultNote,
                          })}
                          title="Fill rolling 16th techno bass"
                        >
                          Bass
                        </button>
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamGeneratePattern, {
                            lane: laneIdx, pattern: activePattern, kind: "euclidean", pulses: 5,
                          })}
                          title="Fill 5/16 Euclidean rhythm"
                        >
                          Euc
                        </button>
                        {seqLanes.length < 8 ? (
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => emit(FRONTEND_EVENTS.jamAddLane, { cloneFrom: laneIdx })}
                            title={`Add a sub-row targeting the same instrument (${targetVal})`}
                          >
                            +Sub
                          </button>
                        ) : null}
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => emit(FRONTEND_EVENTS.jamClearPattern, {
                            lane: laneIdx, pattern: activePattern,
                          })}
                          title="Clear steps on this row"
                        >
                          Clr
                        </button>
                        {seqLanes.length > 1 ? (
                          <button
                            type="button"
                            className="stage-mini-btn is-danger"
                            onClick={() => {
                              if (soundFinderLane === laneIdx) setSoundFinderLane(null);
                              emit(FRONTEND_EVENTS.jamRemoveLane, { lane: laneIdx });
                            }}
                            title="Remove this row"
                          >
                            ×
                          </button>
                        ) : null}
                      </div>
                    </div>

                    <div className="jam-step-grid">
                      {Array.from({ length: 16 }, (_, i) => {
                        const stepIdx = pageStart + i;
                        const st = steps[stepIdx] ?? { active: false, note: lane.defaultNote, accent: false };
                        const inRange = stepIdx < (pat.lengthSteps || 16);
                        const isPlayhead = running && (currentStep % (pat.lengthSteps || 16)) === stepIdx;
                          const polyHere = polyNotes.filter((n) => n.step === stepIdx);
                          const hasNote = st.active || polyHere.length > 0;
                          return (
                            <button
                              key={i}
                              type="button"
                              disabled={!inRange}
                              className={`jam-step-cell ${hasNote ? "is-on" : ""} ${st.accent ? "is-accent" : ""} ${isPlayhead ? "is-head" : ""} ${i % 4 === 0 ? "is-beat" : ""}`}
                              onClick={() => emit(FRONTEND_EVENTS.jamToggleStep, {
                                lane: laneIdx,
                                pattern: activePattern,
                                step: stepIdx,
                              })}
                              onContextMenu={(e) => {
                                e.preventDefault();
                                if (!inRange) return;
                                const nextNote = ((Number(st.note ?? lane.defaultNote) + 2) % 24) + 36;
                                emit(FRONTEND_EVENTS.jamSetStep, {
                                  lane: laneIdx,
                                  pattern: activePattern,
                                  step: stepIdx,
                                  active: true,
                                  note: nextNote,
                                  velocity: st.velocity ?? 100,
                                  accent: !st.accent,
                                  gate: st.gate ?? 0.5,
                                });
                              }}
                              title={`Step ${stepIdx + 1}${polyHere.length > 0 ? ` · ${polyHere.map((n) => formatMidiNote(n.note)).join("+")}` : (st.active ? ` · ${formatMidiNote(st.note)}` : "")}`}
                            >
                              {polyHere.length > 1
                                ? `${polyHere.length}♪`
                                : (polyHere.length === 1
                                    ? formatMidiNote(polyHere[0].note)
                                    : (lane.mode === "melodic" && st.active ? formatMidiNote(st.note) : ""))}
                            </button>
                          );
                      })}
                    </div>
                  </div>

                  {/* Inline Polyphonic 2-Octave Piano Roll (0077) */}
                  {rollOpen ? (
                    <div className="jam-piano-roll">
                      <div className="jam-sound-finder-head">
                        <span className="jam-sound-finder-title">
                          Piano Roll · {lane.name} · Bar {stepPage + 1} (drag cells to extend/shorten)
                        </span>
                        <div className="jam-sound-finder-banks">
                          <select
                            className="jam-roll-select"
                            value={rollRootPc}
                            onChange={(e) => setRollRootPc(Number(e.target.value))}
                            title="Scale root key"
                            aria-label="Piano roll key"
                          >
                            {NOTE_NAMES.map((name, pc) => (
                              <option key={name} value={pc}>{name}</option>
                            ))}
                          </select>
                          <select
                            className="jam-roll-select jam-roll-scale-select"
                            value={rollScaleId}
                            onChange={(e) => setRollScaleId(e.target.value)}
                            title="Highlight notes in scale"
                            aria-label="Piano roll scale"
                          >
                            {ROLL_SCALES.map((sc) => (
                              <option key={sc.id} value={sc.id}>{sc.label}</option>
                            ))}
                          </select>
                          <span className="jam-roll-label">Oct</span>
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => setPianoRollBaseNote((n) => Math.max(12, n - 12))}
                          >
                            −
                          </button>
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => setPianoRollBaseNote((n) => Math.min(96, n + 12))}
                          >
                            +
                          </button>
                          <span className="jam-roll-label">Len</span>
                          {[1, 2, 4, 8].map((len) => (
                            <button
                              key={len}
                              type="button"
                              className={`stage-mini-btn ${pianoRollBrushLen === len ? "is-learning" : ""}`}
                              onClick={() => setPianoRollBrushLen(len)}
                              title={`Default note length on click (${len} step${len > 1 ? "s" : ""})`}
                            >
                              {len}
                            </button>
                          ))}
                          <button
                            type="button"
                            className={`stage-mini-btn ${isRecArmed ? "is-danger is-confirm" : ""}`}
                            onClick={() => emit(FRONTEND_EVENTS.jamSetRecordLane, {
                              lane: isRecArmed ? -1 : laneIdx,
                            })}
                          >
                            {isRecArmed ? "● Recording MIDI" : "● Rec MIDI"}
                          </button>
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => setPianoRollLane(null)}
                          >
                            Done
                          </button>
                        </div>
                      </div>

                      <div className="jam-roll-grid-wrap">
                        {Array.from({ length: 24 }, (_, rowIdx) => {
                          const midiNote = pianoRollBaseNote + (23 - rowIdx);
                          if (midiNote < 0 || midiNote > 127) return null;
                          const pc = midiNote % 12;
                          const isBlack = pc === 1 || pc === 3 || pc === 6 || pc === 8 || pc === 10;
                          const isRootC = pc === 0;
                          const inScale = rollScaleSet ? rollScaleSet.has(pc) : false;
                          const isScaleRoot = rollScaleSet ? pc === rollRootPc : false;
                          const outOfScale = Boolean(rollScaleSet && !inScale);
                          const drumHint = GM_DRUM_HINTS[midiNote];
                          const rowNotes = polyNotes.filter((n) => n.note === midiNote);
                          const dragOnRow = rollDrag && rollDrag.lane === laneIdx && rollDrag.note === midiNote
                            ? rollDrag : null;

                          return (
                            <div
                              key={midiNote}
                              className={`jam-roll-row ${isBlack ? "is-black" : ""} ${isRootC ? "is-c" : ""} ${isScaleRoot ? "is-scale-root" : ""} ${inScale ? "is-in-scale" : ""} ${outOfScale ? "is-out-scale" : ""}`}
                            >
                              <button
                                type="button"
                                className={`jam-roll-key ${isBlack ? "is-black" : ""} ${isScaleRoot ? "is-scale-root" : ""}`}
                                onClick={() => emit(FRONTEND_EVENTS.jamPreviewNote, {
                                  lane: laneIdx, note: midiNote, velocity: 110,
                                })}
                                title={`Audition ${formatMidiNote(midiNote)} (#${midiNote})${drumHint ? ` · ${drumHint}` : ""}`}
                              >
                                <span className="jam-roll-key-note">{formatMidiNote(midiNote)}</span>
                                {drumHint ? (
                                  <span className="jam-roll-key-hint">{drumHint}</span>
                                ) : isScaleRoot ? (
                                  <span className="jam-roll-key-root">ROOT</span>
                                ) : inScale ? (
                                  <span className="jam-roll-key-dot" aria-hidden="true">·</span>
                                ) : null}
                              </button>
                              <div className="jam-roll-cells">
                                {Array.from({ length: 16 }, (_, colIdx) => {
                                  const stepIdx = pageStart + colIdx;
                                  const patLen = pat.lengthSteps || 16;
                                  const inRange = stepIdx < patLen;
                                  const isPlayhead = running && (currentStep % patLen) === stepIdx;
                                  const exactNote = rowNotes.find((n) => n.step === stepIdx);
                                  const heldByNote = !exactNote && rowNotes.find(
                                    (n) => stepIdx > n.step && stepIdx < n.step + (n.lengthSteps || 1),
                                  );
                                  const coveringNote = exactNote || heldByNote;

                                  // Live preview while dragging to draw or resize.
                                  const isDragCovered = dragOnRow
                                    && stepIdx >= dragOnRow.startStep
                                    && stepIdx < dragOnRow.startStep + dragOnRow.curLen;
                                  const isDragStart = dragOnRow && stepIdx === dragOnRow.startStep;
                                  const isResizingThisNote = dragOnRow
                                    && dragOnRow.mode === "resize"
                                    && coveringNote
                                    && coveringNote.step === dragOnRow.startStep;

                                  const showStart = isDragStart || (!isResizingThisNote && Boolean(exactNote));
                                  const showHeld = (isDragCovered && !isDragStart)
                                    || (!isResizingThisNote && Boolean(heldByNote));
                                  const noteEndStep = isDragCovered
                                    ? dragOnRow.startStep + dragOnRow.curLen - 1
                                    : (coveringNote && !isResizingThisNote
                                        ? coveringNote.step + (coveringNote.lengthSteps || 1) - 1
                                        : -1);
                                  const isEnd = (showStart || showHeld) && stepIdx === noteEndStep;

                                  return (
                                    <button
                                      key={colIdx}
                                      type="button"
                                      disabled={!inRange}
                                      className={`jam-roll-cell ${showStart ? "is-start" : ""} ${showHeld ? "is-held" : ""} ${isEnd ? "is-end" : ""} ${isPlayhead ? "is-head" : ""} ${colIdx % 4 === 0 ? "is-beat" : ""}`}
                                      onPointerDown={(e) => {
                                        if (!inRange || e.button !== 0) return;
                                        e.preventDefault();
                                        if (coveringNote) {
                                          setRollDrag({
                                            lane: laneIdx,
                                            pattern: activePattern,
                                            note: midiNote,
                                            startStep: coveringNote.step,
                                            curLen: Math.max(1, stepIdx - coveringNote.step + 1),
                                            mode: "resize",
                                            clickedStart: Boolean(exactNote),
                                            moved: !exactNote,
                                          });
                                        } else {
                                          setRollDrag({
                                            lane: laneIdx,
                                            pattern: activePattern,
                                            note: midiNote,
                                            startStep: stepIdx,
                                            curLen: 1,
                                            mode: "draw",
                                            clickedStart: false,
                                            moved: false,
                                          });
                                        }
                                      }}
                                      onPointerEnter={() => {
                                        if (!rollDrag || !inRange) return;
                                        if (rollDrag.lane !== laneIdx || rollDrag.note !== midiNote) return;
                                        const nextLen = Math.max(1, Math.min(patLen - rollDrag.startStep, stepIdx - rollDrag.startStep + 1));
                                        setRollDrag((prev) => (prev
                                          ? { ...prev, curLen: nextLen, moved: true }
                                          : null));
                                      }}
                                      title={`${formatMidiNote(midiNote)}${drumHint ? ` (${drumHint})` : ""} · Step ${stepIdx + 1} — drag right/left to extend or shorten`}
                                    />
                                  );
                                })}
                              </div>
                            </div>
                          );
                        })}
                      </div>
                    </div>
                  ) : null}

                  {/* Interactive Sound Finder Pad Grid */}
                  {finderOpen ? (
                    <div className="jam-sound-finder">
                      <div className="jam-sound-finder-head">
                        <span className="jam-sound-finder-title">
                          Sound Finder · {lane.name} (click any pad to audition &amp; select)
                        </span>
                        <div className="jam-sound-finder-banks">
                          {SOUND_FINDER_BANKS.map((bank, bIdx) => (
                            <button
                              key={bank.label}
                              type="button"
                              className={`stage-mini-btn ${soundFinderBank === bIdx ? "is-learning" : ""}`}
                              onClick={() => setSoundFinderBank(bIdx)}
                            >
                              {bank.label}
                            </button>
                          ))}
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => setSoundFinderLane(null)}
                          >
                            Done
                          </button>
                        </div>
                      </div>
                      <div className="jam-sound-finder-grid">
                        {Array.from({ length: 24 }, (_, k) => {
                          const midiNote = bankStart + k;
                          if (midiNote > 127) return null;
                          const selected = Number(lane.defaultNote) === midiNote;
                          const hint = GM_DRUM_HINTS[midiNote];
                          return (
                            <button
                              key={midiNote}
                              type="button"
                              className={`jam-sound-pad ${selected ? "is-selected" : ""}`}
                              onClick={() => selectAndPreviewNote(laneIdx, lane, midiNote)}
                              title={`MIDI ${midiNote} (${formatMidiNote(midiNote)})${hint ? ` · ${hint}` : ""}`}
                            >
                              <span className="jam-sound-pad-note">{formatMidiNote(midiNote)}</span>
                              <span className="jam-sound-pad-hint">{hint || `#${midiNote}`}</span>
                            </button>
                          );
                        })}
                      </div>
                    </div>
                  ) : null}
                </div>
              );
            })}
          </div>
        </section>

        {/* 03 · 4-Lane Synced Guitar / Bass Looper */}
        <section className="stage-band" aria-label="Synced Guitar and Bass Looper">
          <div className="bp-section-head stage-band-head">
            <span className="section-index" aria-hidden="true">03</span>
            <h2 className="bp-section-title">Synced Looper</h2>
            <span className="stage-rig-meta">Keys 1–4 arm/overdub on next bar · Mute is instant</span>
          </div>
          <div className="jam-looper-grid">
            {loopLanes.map((lane) => {
              const stIdx = Number(lane.state ?? 0);
              const label = LOOP_STATE_LABELS[stIdx] || "EMPTY";
              const isRec = stIdx === 1 || stIdx === 2 || stIdx === 4;
              const isPlay = stIdx === 3;
              const meterPct = Math.min(100, Math.round(Math.sqrt(Number(lane.level ?? 0)) * 100));

              return (
                <div
                  key={lane.index}
                  className={`jam-loop-pad ${isRec ? "is-rec" : ""} ${isPlay ? "is-play" : ""} ${lane.queued ? "is-queued" : ""}`}
                >
                  <div className="jam-loop-head">
                    <span className="stage-pad-num">{String(lane.index + 1).padStart(2, "0")}</span>
                    <span className="jam-loop-name">{lane.name}</span>
                    <select
                      className="jam-bars-select"
                      value={Number(lane.lengthBars ?? 4)}
                      onChange={(e) => emit(FRONTEND_EVENTS.jamLoopSetBars, {
                        lane: lane.index,
                        bars: Number(e.target.value),
                      })}
                      aria-label={`${lane.name} length in bars`}
                    >
                      {[1, 2, 4, 8, 16].map((b) => (
                        <option key={b} value={b}>{b} bar{b > 1 ? "s" : ""}</option>
                      ))}
                    </select>
                  </div>

                  <button
                    type="button"
                    className={`jam-loop-trigger ${isRec ? "is-rec" : ""} ${isPlay ? "is-play" : ""}`}
                    onClick={() => emit(FRONTEND_EVENTS.jamLoopRecord, { lane: lane.index })}
                  >
                    <span className="jam-loop-state">{label}</span>
                    <span className="jam-loop-sub">
                      {stIdx === 0 ? "Arm Rec" : stIdx === 3 ? "Overdub" : stIdx === 5 ? "Re-record" : "Next Bar"}
                    </span>
                  </button>

                  <div className="stage-chain-meter-track">
                    <div className="stage-chain-meter-fill" style={{ width: `${meterPct}%` }} />
                  </div>

                  <div className="jam-loop-footer">
                    <button
                      type="button"
                      className={`stage-mini-btn ${lane.muted ? "is-danger is-confirm" : ""}`}
                      onClick={() => emit(FRONTEND_EVENTS.jamLoopSetMuted, {
                        lane: lane.index,
                        muted: !lane.muted,
                      })}
                    >
                      {lane.muted ? "MUTED" : "MUTE"}
                    </button>
                    <button
                      type="button"
                      className="stage-mini-btn"
                      onClick={() => emit(FRONTEND_EVENTS.jamLoopPlayToggle, { lane: lane.index })}
                      disabled={stIdx === 0 || stIdx === 1 || stIdx === 2}
                    >
                      {stIdx === 5 ? "PLAY" : "STOP"}
                    </button>
                    <button
                      type="button"
                      className="stage-mini-btn is-danger"
                      onClick={() => emit(FRONTEND_EVENTS.jamLoopClear, { lane: lane.index })}
                      disabled={stIdx === 0}
                    >
                      CLR
                    </button>
                    <JamMidiPill
                      action={`jam:loop:${lane.index}`}
                      bindings={bindings}
                      learnAction={learnAction}
                      showLearn={showLearn}
                    />
                  </div>
                </div>
              );
            })}
          </div>
        </section>
      </div>
    </main>
  );
}
