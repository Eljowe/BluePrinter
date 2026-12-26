import { useEffect, useMemo, useRef, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { LevelMeter } from "./LevelMeter";
import { Tuner } from "./Tuner";
import { IconMoon, IconSun } from "./icons";
import { JamPianoRoll, clampJamPopoverPosition } from "./JamPianoRoll";
import { JamSetsDrawer } from "./JamSetsDrawer";
import { JamSoundFinder } from "./JamSoundFinder";
import { NOTE_NAMES, ROLL_SCALES, formatMidiNote } from "./jamConstants";
import { pitchClassFromName, snippetColor } from "../utils";

const PATTERN_LABELS = ["A", "B", "C", "D"];
// Pattern-chain bar counts cycle through these values on pill click
// (0 = pattern skipped in the chain); right-click decrements numerically.
const CHAIN_BAR_CYCLE = [0, 1, 2, 4, 8];
function nextChainBars(current) {
  const v = Number(current) || 0;
  return CHAIN_BAR_CYCLE.find((x) => x > v) ?? 0;
}
const LOOP_STATE_LABELS = ["EMPTY", "ARMED", "REC", "PLAY", "DUB", "STOP"];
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
  // Right-click Step Inspector: { lane, pattern, step, x, y } — the step is
  // auto-activated on open; edits go through jamSetStep (see emitStepInspector).
  const [stepInspector, setStepInspector] = useState(null);
  const shellRef = useRef(null);
  const stepPopRef = useRef(null);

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
            velocity: rollDrag.velocity ?? 105,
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
  const activeSetKey = String(jamState?.activeSetKey ?? "");
  const activeSetColor = String(jamState?.activeSetColor ?? "");
  const activeSetTags = String(jamState?.activeSetTags ?? "");
  const activeSetComments = String(jamState?.activeSetComments ?? "");
  const activeSetFavourite = Boolean(jamState?.activeSetFavourite);
  const learnAction = String(jamState?.midiLearnAction ?? "");
  const bindings = Array.isArray(jamState?.midiBindings) ? jamState.midiBindings : [];
  const chains = Array.isArray(jamState?.chains) ? jamState.chains : [];
  const loopLanes = Array.isArray(jamState?.loopLanes) ? jamState.loopLanes : [];
  // A lane only carries a bounceable recording once capture finishes:
  // states 3 (Playing), 4 (Overdubbing) and 5 (Stopped) with samples recorded.
  const laneHasAudio = (lane) => {
    const st = Number(lane?.state ?? 0);
    return Number(lane?.lengthSamples ?? 0) > 0 && (st === 3 || st === 4 || st === 5);
  };
  const hasLoopAudio = loopLanes.some(laneHasAudio);
  const sets = Array.isArray(jamState?.sets) ? jamState.sets : [];
  const seqLanes = Array.isArray(jamState?.sequencer?.lanes) ? jamState.sequencer.lanes : [];
  // Pattern chaining: top-level snapshot fields, falling back to the
  // sequencer sub-object (which carries the same values via toVar()).
  const chainEnabled = Boolean(jamState?.chainEnabled ?? jamState?.sequencer?.chainEnabled);
  const chainBarsSource = Array.isArray(jamState?.chainBars)
    ? jamState.chainBars
    : (Array.isArray(jamState?.sequencer?.chainBars) ? jamState.sequencer.chainBars : []);
  const chainBars = PATTERN_LABELS.map((_, idx) => {
    const fallback = idx < 2 ? 2 : 0;
    const v = Number(chainBarsSource[idx] ?? fallback);
    return Number.isFinite(v) ? Math.max(0, Math.min(16, Math.round(v))) : fallback;
  });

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

  // Follow the loaded Jam Set's key in the Piano Roll: when the active set
  // (or its key) changes, parse "<root> <scale>" — matching NOTE_NAMES roots
  // and ROLL_SCALES ids/labels case-insensitively — and sync both selectors.
  // Flat spellings (Bb, Eb…) fall back to pitchClassFromName, which NOTE_NAMES
  // (sharps only) lacks.
  useEffect(() => {
    if (!activeSetId || !activeSetKey.trim()) return;
    const match = activeSetKey.trim().match(/^([A-Ga-g][#b]?)\s+(.+)$/);
    if (!match) return;
    const rootToken = match[1];
    let rootPc = NOTE_NAMES.findIndex((name) => name.toLowerCase() === rootToken.toLowerCase());
    if (rootPc < 0) rootPc = pitchClassFromName(rootToken);
    if (rootPc < 0) return;
    const normalizeScaleToken = (value) => value.trim().toLowerCase().replace(/[\s_-]+/g, " ");
    const scaleToken = normalizeScaleToken(match[2]);
    const scale = ROLL_SCALES.find((s) =>
      normalizeScaleToken(s.id) === scaleToken
      || normalizeScaleToken(s.label) === scaleToken);
    setRollRootPc(rootPc);
    if (scale) setRollScaleId(scale.id);
  }, [activeSetId, activeSetKey]);

  useEffect(() => {
    const onKey = (e) => {
      if (e.defaultPrevented) return;
      if (e.key === "Escape") {
        if (stepInspector) setStepInspector(null);
        else if (learnAction) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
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
  }, [running, learnAction, tunerOpen, pianoRollLane, soundFinderLane, showSets, stepInspector, onToggleTuner, onCloseTuner]);

  // Close the Step Inspector on an outside pointerdown / right-click
  // elsewhere (capture phase, so a right-click on another step closes this
  // one before that cell's handler opens the new inspector).
  useEffect(() => {
    if (!stepInspector) return undefined;
    const onPointerDown = (e) => {
      if (!stepPopRef.current?.contains(e.target)) setStepInspector(null);
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    document.addEventListener("contextmenu", onPointerDown, true);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown, true);
      document.removeEventListener("contextmenu", onPointerDown, true);
    };
  }, [stepInspector]);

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
  const rollRootName = NOTE_NAMES[rollRootPc] ?? "C";
  const currentRollScale = ROLL_SCALES.find((s) => s.id === rollScaleId);
  const currentKeyLabel = currentRollScale && currentRollScale.id !== "off"
    ? `${rollRootName} ${currentRollScale.label}`
    : rollRootName;
  const pageStart = stepPage * 16;

  // Live Step Inspector values, read from the backend-echoed lane/pattern.
  const stepInspLane = stepInspector ? seqLanes[stepInspector.lane] : null;
  const stepInspPat = stepInspLane && stepInspector
    ? (stepInspLane.patterns?.[stepInspector.pattern] ?? null)
    : null;
  const stepInspStep = stepInspector
    ? (stepInspPat?.steps?.[stepInspector.step] ?? null)
    : null;
  const stepInspNote = stepInspStep?.note ?? stepInspLane?.defaultNote ?? 36;
  const stepInspVelocity = Math.max(1, Math.min(127,
    Math.round(Number(stepInspStep?.velocity) || 100)));
  const stepInspAccent = Boolean(stepInspStep?.accent);
  const stepInspGate = Number(stepInspStep?.gate) || 0.5;
  const stepInspActive = Boolean(stepInspStep?.active);
  // What playback (and Audition) actually sounds: drum lanes use the lane note.
  const stepInspSoundingNote = stepInspLane?.mode === "melodic"
    ? stepInspNote
    : (stepInspLane?.defaultNote ?? stepInspNote);

  const emitStepInspector = (patch = {}) => {
    if (!stepInspector || !stepInspLane) return;
    emit(FRONTEND_EVENTS.jamSetStep, {
      lane: stepInspector.lane,
      pattern: stepInspector.pattern,
      step: stepInspector.step,
      active: patch.active ?? stepInspActive,
      note: stepInspNote,
      velocity: patch.velocity ?? stepInspVelocity,
      accent: patch.accent ?? stepInspAccent,
      gate: patch.gate ?? stepInspGate,
    });
  };

  return (
    <main className="app daw-shell jam-shell" ref={shellRef}>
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

          <div className="jam-topbar-keyscale" title="Key / Scale — shared with the Piano Roll and Jam Sets">
            <span className="jam-roll-label">Key</span>
            <select
              className="jam-roll-select jam-topbar-key-select"
              value={rollRootPc}
              onChange={(e) => setRollRootPc(Number(e.target.value))}
              aria-label="Jam key root"
              title="Key (shared with Piano Roll)"
            >
              {NOTE_NAMES.map((name, pc) => (
                <option key={name} value={pc}>{name}</option>
              ))}
            </select>
            <select
              className="jam-roll-select jam-roll-scale-select jam-topbar-scale-select"
              value={rollScaleId}
              onChange={(e) => setRollScaleId(e.target.value)}
              aria-label="Jam scale"
              title="Scale (shared with Piano Roll)"
            >
              {ROLL_SCALES.map((sc) => (
                <option key={sc.id} value={sc.id}>{sc.label}</option>
              ))}
            </select>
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
          <JamSetsDrawer
            sets={sets}
            activeSetId={activeSetId}
            activeSetName={activeSetName}
            activeSetKey={activeSetKey}
            activeSetColor={activeSetColor}
            activeSetTags={activeSetTags}
            activeSetComments={activeSetComments}
            activeSetFavourite={activeSetFavourite}
            bpm={bpmDisplay}
            currentKeyLabel={currentKeyLabel}
          />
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
                const chainColor = snippetColor(c.color);
                return (
                  <div
                    key={c.id}
                    className={`jam-inst-strip ${c.muted ? "is-muted" : ""} ${chainColor ? "has-chain-color" : ""}`}
                    style={chainColor ? { "--chain-accent": chainColor.main, "--chain-accent-soft": chainColor.soft } : undefined}
                  >
                    <div className="jam-inst-head">
                      <span className="jam-inst-name">
                        {chainColor ? (
                          <span
                            className="jam-chain-color-dot"
                            style={{ background: chainColor.main }}
                            title={`${c.name}: ${chainColor.label}`}
                            aria-hidden="true"
                          />
                        ) : null}
                        <span className="stage-chain-name">{c.name}</span>
                      </span>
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
                    {chainEnabled ? (
                      <button
                        type="button"
                        className={`jam-chain-bars-pill ${chainBars[idx] > 0 ? "is-on" : "is-off"}`}
                        onClick={() => emit(FRONTEND_EVENTS.jamSetPatternChain, {
                          pattern: idx,
                          bars: nextChainBars(chainBars[idx]),
                        })}
                        onContextMenu={(e) => {
                          e.preventDefault();
                          emit(FRONTEND_EVENTS.jamSetPatternChain, {
                            pattern: idx,
                            bars: Math.max(0, chainBars[idx] - 1),
                          });
                        }}
                        title={`Pattern ${lbl}: ${chainBars[idx] > 0 ? `${chainBars[idx]} bars` : "skipped"} in chain — click cycles 0 → 1 → 2 → 4 → 8 → 0, right-click decrements`}
                        aria-label={`Pattern ${lbl} chain length ${chainBars[idx]} bars. Click to cycle, right-click to decrement.`}
                      >
                        {chainBars[idx] > 0 ? chainBars[idx] : "—"}
                      </button>
                    ) : null}
                  </span>
                ))}
                <button
                  type="button"
                  className={`stage-mini-btn jam-chain-toggle ${chainEnabled ? "is-on" : ""}`}
                  aria-pressed={chainEnabled}
                  onClick={() => emit(FRONTEND_EVENTS.jamSetPatternChain, { enabled: !chainEnabled })}
                  title="Pattern chain: auto-advance A → B → C → D after each pattern's bar count (0 = skip). A manual pattern queue still wins at the next bar."
                >
                  {chainEnabled ? "Chain ON" : "Chain"}
                </button>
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
              const targetChain = lane.targetKind === "chain"
                ? chains.find((ch) => ch.id === lane.targetChainId)
                : null;
              const targetColor = snippetColor(targetChain?.color);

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

                      {targetColor ? (
                        <span
                          className="jam-lane-color-dot"
                          style={{ background: targetColor.main }}
                          title={`${targetChain.name}: ${targetColor.label}`}
                          aria-hidden="true"
                        />
                      ) : null}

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
                                // Open the Step Inspector, auto-activating the
                                // step (preserving its stored settings) if off.
                                if (!st.active) {
                                  emit(FRONTEND_EVENTS.jamSetStep, {
                                    lane: laneIdx,
                                    pattern: activePattern,
                                    step: stepIdx,
                                    active: true,
                                    note: st.note ?? lane.defaultNote,
                                    velocity: st.velocity ?? 100,
                                    accent: Boolean(st.accent),
                                    gate: st.gate ?? 0.5,
                                  });
                                }
                                const pos = clampJamPopoverPosition(e.clientX, e.clientY, shellRef.current, 240, 256);
                                setStepInspector({
                                  lane: laneIdx,
                                  pattern: activePattern,
                                  step: stepIdx,
                                  x: pos.x,
                                  y: pos.y,
                                });
                              }}
                              title={`Step ${stepIdx + 1}${polyHere.length > 0 ? ` · ${polyHere.map((n) => formatMidiNote(n.note)).join("+")}` : (st.active ? ` · ${formatMidiNote(st.note)}` : "")} · Right-click for Step Inspector`}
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
                    <JamPianoRoll
                      lane={lane}
                      laneIdx={laneIdx}
                      pattern={pat}
                      polyNotes={polyNotes}
                      stepPage={stepPage}
                      setStepPage={setStepPage}
                      activePattern={activePattern}
                      running={running}
                      currentStep={currentStep}
                      isRecArmed={isRecArmed}
                      rollRootPc={rollRootPc}
                      rollScaleId={rollScaleId}
                      pianoRollBaseNote={pianoRollBaseNote}
                      pianoRollBrushLen={pianoRollBrushLen}
                      rollDrag={rollDrag}
                      setRollRootPc={setRollRootPc}
                      setRollScaleId={setRollScaleId}
                      setPianoRollBaseNote={setPianoRollBaseNote}
                      setPianoRollBrushLen={setPianoRollBrushLen}
                      setRollDrag={setRollDrag}
                      onClose={() => setPianoRollLane(null)}
                    />
                  ) : null}

                  {/* Interactive Sound Finder Pad Grid */}
                  {finderOpen ? (
                    <JamSoundFinder
                      lane={lane}
                      soundFinderBank={soundFinderBank}
                      setSoundFinderBank={setSoundFinderBank}
                      onSelectNote={(note) => selectAndPreviewNote(laneIdx, lane, note)}
                      onClose={() => setSoundFinderLane(null)}
                    />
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
            <button
              type="button"
              className="stage-mini-btn"
              onClick={() => emit(FRONTEND_EVENTS.jamBounceToLibrary, { name: activeSetName || "Jam Bounce" })}
              disabled={!hasLoopAudio}
              title="Bounce the full jam loop mix to the Snippet Library"
            >
              Bounce to Library
            </button>
            <button
              type="button"
              className="stage-mini-btn"
              onClick={() => emit(FRONTEND_EVENTS.jamExportStems)}
              disabled={!hasLoopAudio}
              title="Export each recorded loop lane plus the mix as WAV stems to a folder"
            >
              Export Stems
            </button>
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
                    <LaneNameInput
                      value={lane.name}
                      onCommit={(newName) => emit(FRONTEND_EVENTS.jamLoopSetName, {
                        lane: lane.index,
                        name: newName,
                      })}
                    />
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
                    {laneHasAudio(lane) ? (
                      <button
                        type="button"
                        className="stage-mini-btn"
                        onClick={() => emit(FRONTEND_EVENTS.jamBounceToLibrary, {
                          lane: lane.index,
                          name: lane.name,
                        })}
                        title={`Bounce ${lane.name} to the Snippet Library`}
                      >
                        → Lib
                      </button>
                    ) : null}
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

      {stepInspector && stepInspLane ? (
        <div
          ref={stepPopRef}
          className="jam-popover jam-step-popover"
          role="dialog"
          aria-label={`Step inspector step ${stepInspector.step + 1}`}
          style={{ left: stepInspector.x, top: stepInspector.y }}
          onContextMenu={(e) => e.preventDefault()}
        >
          <div className="jam-pop-head">
            <span className="jam-pop-title">
              {`Step ${stepInspector.step + 1} · ${formatMidiNote(stepInspSoundingNote)}`}
            </span>
            <button
              type="button"
              className="stage-mini-btn jam-pop-close"
              onClick={() => setStepInspector(null)}
              aria-label="Close step inspector"
              title="Close (Esc)"
            >
              ×
            </button>
          </div>

          <div className="jam-pop-row">
            <span className="jam-pop-label" id="jam-step-vel-label">Velocity</span>
            <input
              type="range"
              className="jam-pop-slider"
              min={1}
              max={127}
              value={stepInspVelocity}
              onChange={(e) => emitStepInspector({ velocity: Number(e.target.value) })}
              aria-labelledby="jam-step-vel-label"
              aria-valuetext={`${stepInspVelocity} of 127`}
            />
            <span className="jam-pop-value">{stepInspVelocity}</span>
          </div>

          <div className="jam-pop-row">
            <span className="jam-pop-label" id="jam-step-accent-label">Accent</span>
            <button
              type="button"
              className={`stage-mini-btn ${stepInspAccent ? "is-learning" : ""}`}
              aria-pressed={stepInspAccent}
              aria-labelledby="jam-step-accent-label"
              onClick={() => emitStepInspector({ accent: !stepInspAccent })}
              title="Accent boosts this step to velocity 127"
            >
              {stepInspAccent ? "Accent On" : "Accent Off"}
            </button>
          </div>

          <div className="jam-pop-row jam-pop-row--stack">
            <span className="jam-pop-label" id="jam-step-gate-label">Gate / Sustain</span>
            <div className="jam-pop-chips" role="group" aria-labelledby="jam-step-gate-label">
              {[
                { label: "25%", value: 0.25 },
                { label: "50%", value: 0.5 },
                { label: "75%", value: 0.75 },
                { label: "95%", value: 0.95 },
                { label: "100% Tie", value: 1 },
              ].map((chip) => {
                const chipActive = chip.value === 1
                  ? stepInspGate >= 0.95
                  : Math.abs(stepInspGate - chip.value) < 0.01;
                return (
                  <button
                    key={chip.label}
                    type="button"
                    className={`stage-mini-btn ${chipActive ? "is-learning" : ""}`}
                    aria-pressed={chipActive}
                    onClick={() => emitStepInspector({ gate: chip.value })}
                    title={chip.value === 1
                      ? "Tie for the full step (backend caps gate at 95%)"
                      : `Gate ${chip.label} of one step`}
                  >
                    {chip.label}
                  </button>
                );
              })}
            </div>
          </div>

          <div className="jam-pop-actions">
            <button
              type="button"
              className="stage-mini-btn"
              onClick={() => emit(FRONTEND_EVENTS.jamPreviewNote, {
                lane: stepInspector.lane,
                note: stepInspSoundingNote,
                velocity: stepInspAccent ? 127 : stepInspVelocity,
              })}
              title={`Audition ${formatMidiNote(stepInspSoundingNote)}${stepInspAccent ? " at accented velocity 127" : ` at velocity ${stepInspVelocity}`}`}
            >
              ▶ Audition
            </button>
            <button
              type="button"
              className="stage-mini-btn is-danger"
              onClick={() => {
                emitStepInspector({ active: false });
                setStepInspector(null);
              }}
              title="Deactivate this step (settings are kept)"
            >
              Clear Step
            </button>
          </div>
        </div>
      ) : null}
    </main>
  );
}
