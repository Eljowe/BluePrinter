import { useEffect, useMemo, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { LevelMeter } from "./LevelMeter";
import { Tuner } from "./Tuner";
import { IconMoon, IconSun } from "./icons";
import { snippetColor } from "../utils";

const MAX_SCENES = 8;
const MAX_STOMPBOXES = 8;

function isEditableTarget(el) {
  if (!el) return false;
  const tag = el.tagName;
  return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || el.isContentEditable;
}

function MidiLearnPill({ action, bindings, learnAction, editMode }) {
  const binding = bindings.find((b) => b.action === action);
  const learning = learnAction === action;

  if (!editMode) {
    return binding ? (
      <span className="stage-midi-badge" title={`MIDI footswitch: ${binding.label}`}>
        {binding.label}
      </span>
    ) : null;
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
            aria-label="Clear MIDI binding"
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
        title={learning ? "Waiting for MIDI pedal — click to cancel" : "Click then press your MIDI footswitch"}
      >
        {learning ? "Press…" : "Learn"}
      </button>
    </span>
  );
}

export function StageMode({
  iconUrl,
  liveState,
  transport,
  songs,
  theme,
  onToggleTheme,
  tunerOpen,
  onToggleTuner,
  onCloseTuner,
  onTunerReferenceChange,
  onTunerMonitorMuteChange,
  onExit,
  onSwitchWorkspace,
  onResetClip,
}) {
  const [editMode, setEditMode] = useState(false);
  const [rigNameDraft, setRigNameDraft] = useState("");
  const [confirmDeleteRigId, setConfirmDeleteRigId] = useState("");
  const [editingSceneIdx, setEditingSceneIdx] = useState(null);
  const [sceneDraft, setSceneDraft] = useState({
    name: "",
    bpm: "",
    clockAction: "keep",
    drumPcChannel: 10,
    drumPcProgram: "",
  });
  const [stompDraft, setStompDraft] = useState({
    label: "",
    target: "chainInput",
    chainId: "",
    slotIndex: 0,
  });

  const scenes = Array.isArray(liveState?.scenes) ? liveState.scenes : [];
  const stompboxes = Array.isArray(liveState?.stompboxes) ? liveState.stompboxes : [];
  const rigs = Array.isArray(liveState?.rigs) ? liveState.rigs : [];
  const bindings = Array.isArray(liveState?.midiBindings) ? liveState.midiBindings : [];
  const chains = Array.isArray(liveState?.chains) ? liveState.chains : [];
  const learnAction = String(liveState?.midiLearnAction ?? "");
  const activeSceneIndex = Number(liveState?.activeSceneIndex ?? -1);
  const activeSongIndex = Number(liveState?.activeSongIndex ?? -1);
  const activeRigId = String(liveState?.activeRigId ?? "");
  const activeRigName = String(liveState?.activeRigName ?? "");
  const songList = Array.isArray(songs) ? songs : [];
  const activeSong = activeSongIndex >= 0 && activeSongIndex < songList.length
    ? songList[activeSongIndex]
    : null;

  // WebViewEditor emits { chain, level, peak } per chain.
  const chainLevels = useMemo(() => {
    const map = new Map();
    for (const c of Array.isArray(transport?.chainLevels) ? transport.chainLevels : []) {
      const key = c.chain ?? c.id;
      if (key) map.set(key, c);
    }
    return map;
  }, [transport?.chainLevels]);

  useEffect(() => {
    emit(FRONTEND_EVENTS.getLiveState);
  }, []);

  useEffect(() => {
    const onKey = (e) => {
      if (e.defaultPrevented) return;
      if (e.key === "Escape") {
        if (learnAction) {
          emit(FRONTEND_EVENTS.liveMidiLearnCancel);
        } else if (tunerOpen) {
          onCloseTuner?.();
        } else if (editingSceneIdx !== null) {
          setEditingSceneIdx(null);
        } else if (confirmDeleteRigId) {
          setConfirmDeleteRigId("");
        } else if (!editMode) {
          onExit?.();
        }
        return;
      }

      if (e.metaKey || e.ctrlKey || e.altKey) return;
      if (isEditableTarget(e.target) || isEditableTarget(document.activeElement)) return;

      if (e.key === "t" || e.key === "T") {
        e.preventDefault();
        onToggleTuner?.();
        return;
      }

      if (!editMode && !tunerOpen) {
        if (e.key >= "1" && e.key <= "8") {
          const idx = Number(e.key) - 1;
          if (scenes[idx]) {
            e.preventDefault();
            emit(FRONTEND_EVENTS.liveSelectScene, { index: idx });
          }
          return;
        }
        if (e.key === "[" && scenes.length > 0) {
          e.preventDefault();
          emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: -1 });
          return;
        }
        if (e.key === "]" && scenes.length > 0) {
          e.preventDefault();
          emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: 1 });
        }
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [learnAction, tunerOpen, editingSceneIdx, confirmDeleteRigId, editMode, scenes, onExit, onToggleTuner, onCloseTuner]);

  const openSceneEditor = (idx) => {
    const existing = scenes[idx];
    setEditingSceneIdx(idx);
    setSceneDraft({
      name: existing?.name ?? `Scene ${idx + 1}`,
      bpm: existing && Number(existing.bpm) > 0 ? String(Math.round(Number(existing.bpm))) : "",
      clockAction: existing?.clockAction ?? "keep",
      drumPcChannel: Number(existing?.drumPcChannel ?? 10),
      drumPcProgram: existing && Number(existing.drumPcProgram) >= 0 ? String(existing.drumPcProgram) : "",
    });
  };

  const commitSceneMeta = () => {
    if (editingSceneIdx === null) return;
    const bpmNum = Number(sceneDraft.bpm);
    const pcNum = sceneDraft.drumPcProgram === "" ? -1 : Number(sceneDraft.drumPcProgram);
    const payload = {
      index: editingSceneIdx,
      name: sceneDraft.name.trim() || `Scene ${editingSceneIdx + 1}`,
      bpm: Number.isFinite(bpmNum) && bpmNum > 0 ? bpmNum : 0,
      clockAction: sceneDraft.clockAction,
      drumPcChannel: Number(sceneDraft.drumPcChannel) || 1,
      drumPcProgram: Number.isFinite(pcNum) && pcNum >= 0 ? pcNum : -1,
    };
    if (editingSceneIdx < scenes.length) {
      emit(FRONTEND_EVENTS.liveUpdateScene, payload);
    } else {
      emit(FRONTEND_EVENTS.liveCaptureScene, payload);
    }
    setEditingSceneIdx(null);
  };

  const handleCaptureScene = (idx) => {
    const existing = scenes[idx];
    emit(FRONTEND_EVENTS.liveCaptureScene, {
      index: idx,
      name: existing?.name ?? `Scene ${idx + 1}`,
      bpm: Number(existing?.bpm ?? 0),
      clockAction: existing?.clockAction ?? "keep",
      drumPcChannel: Number(existing?.drumPcChannel ?? 10),
      drumPcProgram: existing && Number(existing.drumPcProgram) >= 0 ? Number(existing.drumPcProgram) : -1,
    });
  };

  const handleAddStompbox = () => {
    if (stompboxes.length >= MAX_STOMPBOXES) return;
    const chainId = stompDraft.chainId || chains[0]?.id || "";
    if (!chainId) return;
    const chainObj = chains.find((c) => c.id === chainId);
    const fallbackLabel = stompDraft.target === "slotBypass"
      ? (chainObj?.slots?.[stompDraft.slotIndex]?.name || `Slot ${stompDraft.slotIndex + 1}`)
      : (chainObj?.name || chainId);
    emit(FRONTEND_EVENTS.liveSetStompbox, {
      index: stompboxes.length,
      label: stompDraft.label.trim() || fallbackLabel,
      target: stompDraft.target,
      chainId,
      slotIndex: Number(stompDraft.slotIndex) || 0,
    });
    setStompDraft((prev) => ({ ...prev, label: "" }));
  };

  const handleSaveRig = () => {
    const name = rigNameDraft.trim() || activeRigName || "Live Rig";
    emit(FRONTEND_EVENTS.liveSaveRig, { name, id: activeRigId });
    setRigNameDraft("");
  };

  const handleLinkRigToSong = () => {
    if (!activeSong || !activeRigId) return;
    emit(FRONTEND_EVENTS.saveSongNow, {
      song: {
        ...activeSong,
        liveRigId: activeRigId,
        defaultSceneIndex: activeSceneIndex >= 0 ? activeSceneIndex : 0,
      },
    });
  };

  const bpmDisplay = Math.round(Number(transport?.bpm ?? 120));
  const clockOn = Boolean(transport?.midiClockEnabled);
  const selectedStompChain = chains.find((c) => c.id === (stompDraft.chainId || chains[0]?.id));
  const visibleSceneIndices = editMode
    ? Array.from({ length: MAX_SCENES }, (_, i) => i)
    : scenes.map((_, i) => i);
  const showStompSection = editMode || stompboxes.length > 0;

  return (
    <main className={`app daw-shell stage-shell ${editMode ? "is-edit" : "is-perform"}`}>
      <header className="daw-topbar stage-topbar">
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
              onClick={onExit}
              title="Return to Studio workspace (Esc)"
            >
              Studio
            </button>
            <button
              type="button"
              className="workspace-mode-btn"
              aria-pressed="false"
              onClick={() => onSwitchWorkspace?.("jam")}
              title="Switch to Jam Mode"
            >
              Jam
            </button>
            <button
              type="button"
              className="workspace-mode-btn is-active"
              aria-pressed="true"
            >
              Stage
            </button>
          </div>
        </div>

        <div className="stage-nav-group">
          <button
            type="button"
            className="stage-nav-btn"
            onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "song", delta: -1 })}
            title="Previous song or rig"
            aria-label="Previous song or rig"
          >
            ←
          </button>
          <MidiLearnPill action="song:prev" bindings={bindings} learnAction={learnAction} editMode={editMode} />

          {songList.length > 0 ? (
            <select
              className="stage-song-select"
              value={activeSongIndex >= 0 ? String(activeSongIndex) : ""}
              onChange={(e) => emit(FRONTEND_EVENTS.liveSelectSong, {
                index: e.target.value === "" ? -1 : Number(e.target.value),
              })}
              aria-label="Active stage song or rig"
            >
              <option value="">{activeRigName ? `Rig: ${activeRigName}` : "Standalone Rig"}</option>
              {songList.map((s, idx) => (
                <option key={s.id} value={String(idx)}>
                  {idx + 1}. {s.name} ({Math.round(s.bpm)} BPM)
                </option>
              ))}
            </select>
          ) : (
            <span className="stage-rig-title">
              {activeRigName || "Live Rig"}
            </span>
          )}

          <button
            type="button"
            className="stage-nav-btn"
            onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "song", delta: 1 })}
            title="Next song or rig"
            aria-label="Next song or rig"
          >
            →
          </button>
          <MidiLearnPill action="song:next" bindings={bindings} learnAction={learnAction} editMode={editMode} />
        </div>

        <div className="daw-topbar-right stage-status-cluster">
          <div className="stage-bpm-readout" title="Current tempo and MIDI clock state">
            <span className="stage-bpm-num">{bpmDisplay}</span>
            <span className="stage-bpm-unit">BPM</span>
            <span className={`stage-clock-tag ${clockOn ? "is-live" : ""}`}>
              {clockOn ? "CLK" : "OFF"}
            </span>
          </div>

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

          <div className="stage-tuner-wrap">
            <button
              type="button"
              className={`header-tool ${tunerOpen ? "is-open" : ""}`}
              onClick={onToggleTuner}
              aria-expanded={tunerOpen}
              title="Toggle stage tuner (T)"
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
            className={`header-tool ${editMode ? "is-open" : ""}`}
            onClick={() => {
              if (editMode && learnAction) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
              setConfirmDeleteRigId("");
              setEditMode((v) => !v);
            }}
            aria-pressed={editMode}
            title={editMode ? "Lock into Perform mode" : "Unlock to edit Scenes, Stompboxes, Rigs, and MIDI Learn"}
          >
            {editMode ? "Done" : "Edit"}
          </button>

          <button
            type="button"
            className="header-tool theme-toggle-btn"
            onClick={onToggleTheme}
            aria-label={theme === "dark" ? "Switch to light mode" : "Switch to dark mode"}
            title={theme === "dark" ? "Switch to light mode" : "Switch to dark mode"}
            aria-pressed={theme === "dark"}
          >
            {theme === "dark" ? <IconSun size={13} /> : <IconMoon size={13} />}
          </button>
        </div>
      </header>

      <div className={`stage-body ${activeSong ? "has-song" : ""}`}>
        <div className="stage-main-col">
          {/* 01 · Scenes */}
          <section className="stage-band" aria-label="Scenes">
            <div className="bp-section-head stage-band-head">
              <span className="section-index" aria-hidden="true">01</span>
              <h2 className="bp-section-title">Scenes</h2>
              <div className="stage-scene-nav">
                {activeSong && activeRigName ? (
                  <span className="stage-rig-meta">Rig: {activeRigName}</span>
                ) : null}
                <button
                  type="button"
                  className="stage-mini-btn"
                  onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: -1 })}
                  disabled={scenes.length === 0}
                  title="Previous scene ([)"
                >
                  ← Prev
                </button>
                <MidiLearnPill action="scene:prev" bindings={bindings} learnAction={learnAction} editMode={editMode} />
                <button
                  type="button"
                  className="stage-mini-btn"
                  onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: 1 })}
                  disabled={scenes.length === 0}
                  title="Next scene (])"
                >
                  Next →
                </button>
                <MidiLearnPill action="scene:next" bindings={bindings} learnAction={learnAction} editMode={editMode} />
              </div>
            </div>

            {!editMode && visibleSceneIndices.length === 0 ? (
              <div className="stage-empty-state">
                <p className="stage-empty-hint">
                  No scenes captured yet. Switch to Edit to snapshot your current FX chains into Scene 1.
                </p>
                <button
                  type="button"
                  className="btn btn-primary btn-sm"
                  onClick={() => setEditMode(true)}
                >
                  Edit Rig
                </button>
              </div>
            ) : (
              <div className={`stage-scene-grid ${!editMode && visibleSceneIndices.length <= 2 ? "is-wide" : ""}`}>
                {visibleSceneIndices.map((idx) => {
                  const scene = scenes[idx];
                  const isActive = idx === activeSceneIndex && Boolean(scene);
                  const action = `scene:${idx}`;
                  const activeChainNames = scene
                    ? (scene.chains || [])
                        .filter((c) => !c.inputMuted && !c.hardMuted)
                        .map((c) => chains.find((x) => x.id === c.chainId)?.name || c.chainId)
                    : [];

                  return (
                    <div
                      key={idx}
                      role="button"
                      tabIndex={scene || editMode ? 0 : -1}
                      className={`stage-scene-pad ${isActive ? "is-active" : ""} ${!scene ? "is-empty" : ""}`}
                      onClick={() => {
                        if (scene) emit(FRONTEND_EVENTS.liveSelectScene, { index: idx });
                        else if (editMode) handleCaptureScene(idx);
                      }}
                      onKeyDown={(e) => {
                        if (e.key === "Enter" || e.key === " ") {
                          e.preventDefault();
                          if (scene) emit(FRONTEND_EVENTS.liveSelectScene, { index: idx });
                          else if (editMode) handleCaptureScene(idx);
                        }
                      }}
                    >
                      <div className="stage-pad-top">
                        <span className="stage-pad-num">{String(idx + 1).padStart(2, "0")}</span>
                        <MidiLearnPill action={action} bindings={bindings} learnAction={learnAction} editMode={editMode} />
                      </div>
                      <div className="stage-pad-name">
                        {scene ? scene.name : "Capture scene"}
                      </div>
                      {scene ? (
                        <div className="stage-pad-meta">
                          {activeChainNames.length > 0 ? activeChainNames.join(" · ") : "All muted"}
                        </div>
                      ) : null}
                      {scene && (Number(scene.bpm) > 0 || Number(scene.drumPcProgram) >= 0 || scene.clockAction !== "keep") ? (
                        <div className="stage-pad-tags">
                          {Number(scene.bpm) > 0 ? <span className="stage-tag">{Math.round(scene.bpm)} BPM</span> : null}
                          {scene.clockAction !== "keep" ? (
                            <span className="stage-tag">CLK {scene.clockAction.toUpperCase()}</span>
                          ) : null}
                          {Number(scene.drumPcProgram) >= 0 ? (
                            <span className="stage-tag">
                              PC {scene.drumPcProgram} · CH {scene.drumPcChannel}
                            </span>
                          ) : null}
                        </div>
                      ) : null}
                      {editMode ? (
                        <div className="stage-pad-edit-row" onClick={(e) => e.stopPropagation()}>
                          <button
                            type="button"
                            className="stage-mini-btn"
                            onClick={() => handleCaptureScene(idx)}
                            title="Snapshot current chain states into this scene"
                          >
                            {scene ? "Recapture" : "Capture"}
                          </button>
                          {scene ? (
                            <>
                              <button
                                type="button"
                                className="stage-mini-btn"
                                onClick={() => openSceneEditor(idx)}
                              >
                                Settings
                              </button>
                              <button
                                type="button"
                                className="stage-mini-btn is-danger"
                                onClick={() => emit(FRONTEND_EVENTS.liveDeleteScene, { index: idx })}
                              >
                                Clear
                              </button>
                            </>
                          ) : null}
                        </div>
                      ) : null}
                    </div>
                  );
                })}
              </div>
            )}

            {editMode && editingSceneIdx !== null ? (
              <div className="stage-inline-editor">
                <div className="stage-inline-editor-head">
                  <span>Scene {String(editingSceneIdx + 1).padStart(2, "0")} Settings</span>
                </div>
                <div className="stage-edit-fields">
                  <label>
                    Name
                    <input
                      type="text"
                      value={sceneDraft.name}
                      onChange={(e) => setSceneDraft((p) => ({ ...p, name: e.target.value }))}
                      maxLength={40}
                    />
                  </label>
                  <label>
                    BPM (blank = keep)
                    <input
                      type="number"
                      min={20}
                      max={300}
                      placeholder="Keep"
                      value={sceneDraft.bpm}
                      onChange={(e) => setSceneDraft((p) => ({ ...p, bpm: e.target.value }))}
                    />
                  </label>
                  <label>
                    MIDI Clock
                    <select
                      value={sceneDraft.clockAction}
                      onChange={(e) => setSceneDraft((p) => ({ ...p, clockAction: e.target.value }))}
                    >
                      <option value="keep">Keep</option>
                      <option value="start">Start</option>
                      <option value="stop">Stop</option>
                    </select>
                  </label>
                  <label>
                    Drum PC Ch
                    <input
                      type="number"
                      min={1}
                      max={16}
                      value={sceneDraft.drumPcChannel}
                      onChange={(e) => setSceneDraft((p) => ({ ...p, drumPcChannel: e.target.value }))}
                    />
                  </label>
                  <label>
                    Drum PC # (blank = none)
                    <input
                      type="number"
                      min={0}
                      max={127}
                      placeholder="None"
                      value={sceneDraft.drumPcProgram}
                      onChange={(e) => setSceneDraft((p) => ({ ...p, drumPcProgram: e.target.value }))}
                    />
                  </label>
                </div>
                <div className="stage-edit-actions">
                  <button type="button" className="btn btn-primary btn-sm" onClick={commitSceneMeta}>
                    Save Scene
                  </button>
                  <button type="button" className="btn btn-ghost btn-sm" onClick={() => setEditingSceneIdx(null)}>
                    Cancel
                  </button>
                </div>
              </div>
            ) : null}
          </section>

          {/* 02 · Stompboxes */}
          {showStompSection ? (
            <section className="stage-band" aria-label="Stompboxes">
              <div className="bp-section-head stage-band-head">
                <span className="section-index" aria-hidden="true">02</span>
                <h2 className="bp-section-title">Stompboxes</h2>
              </div>

              {stompboxes.length > 0 ? (
                <div className="stage-stomp-row">
                  {stompboxes.map((st, idx) => {
                    const stompChain = chains.find((c) => c.id === st.chainId);
                    const stompColor = snippetColor(stompChain?.color);
                    return (
                    <div
                      key={idx}
                      role="button"
                      tabIndex={0}
                      className={`stage-stomp-pad ${st.active ? "is-on" : ""} ${stompColor ? "has-chain-color" : ""}`}
                      style={stompColor ? { "--chain-accent": stompColor.main, "--chain-accent-soft": stompColor.soft } : undefined}
                      onClick={() => emit(FRONTEND_EVENTS.liveToggleStompbox, { index: idx })}
                      onKeyDown={(e) => {
                        if (e.key === "Enter" || e.key === " ") {
                          e.preventDefault();
                          emit(FRONTEND_EVENTS.liveToggleStompbox, { index: idx });
                        }
                      }}
                    >
                      <span className={`stage-stomp-ind ${st.active ? "is-on" : ""}`} aria-hidden="true" />
                      {stompColor ? (
                        <span
                          className="stage-chain-color-dot"
                          style={{ background: stompColor.main }}
                          title={`${stompChain.name}: ${stompColor.label}`}
                          aria-hidden="true"
                        />
                      ) : null}
                      <span className="stage-stomp-label">{st.label || `Stomp ${idx + 1}`}</span>
                      <MidiLearnPill action={`stomp:${idx}`} bindings={bindings} learnAction={learnAction} editMode={editMode} />
                      {editMode ? (
                        <button
                          type="button"
                          className="stage-mini-btn is-danger"
                          onClick={(e) => {
                            e.stopPropagation();
                            emit(FRONTEND_EVENTS.liveClearStompbox, { index: idx });
                          }}
                          aria-label={`Remove ${st.label || `Stomp ${idx + 1}`}`}
                        >
                          ×
                        </button>
                      ) : null}
                    </div>
                    );
                  })}
                </div>
              ) : null}

              {editMode && stompboxes.length < MAX_STOMPBOXES && chains.length === 0 ? (
                <p className="stage-empty-hint">
                  Add at least one FX chain in Studio to configure stompbox toggles.
                </p>
              ) : null}

              {editMode && stompboxes.length < MAX_STOMPBOXES && chains.length > 0 ? (
                <div className="stage-inline-editor stage-stomp-add">
                  <input
                    type="text"
                    placeholder="Stomp label (optional)"
                    value={stompDraft.label}
                    onChange={(e) => setStompDraft((p) => ({ ...p, label: e.target.value }))}
                    maxLength={32}
                  />
                  <select
                    value={stompDraft.target}
                    onChange={(e) => setStompDraft((p) => ({ ...p, target: e.target.value }))}
                  >
                    <option value="chainInput">Chain Input (Trails)</option>
                    <option value="chainMute">Chain Hard Mute</option>
                    <option value="slotBypass">Plugin Slot Bypass</option>
                  </select>
                  <select
                    value={stompDraft.chainId || chains[0]?.id || ""}
                    onChange={(e) => setStompDraft((p) => ({ ...p, chainId: e.target.value, slotIndex: 0 }))}
                  >
                    {chains.map((c) => (
                      <option key={c.id} value={c.id}>{c.name}</option>
                    ))}
                  </select>
                  {stompDraft.target === "slotBypass" && selectedStompChain ? (
                    <select
                      value={stompDraft.slotIndex}
                      onChange={(e) => setStompDraft((p) => ({ ...p, slotIndex: Number(e.target.value) }))}
                    >
                      {(selectedStompChain.slots || []).map((s, i) => (
                        <option key={i} value={i}>{i + 1}. {s.name}</option>
                      ))}
                    </select>
                  ) : null}
                  <button type="button" className="btn btn-sm btn-primary" onClick={handleAddStompbox}>
                    + Add Stomp
                  </button>
                </div>
              ) : null}
            </section>
          ) : null}

          {/* 03 · Live Chain Status */}
          <section className="stage-band" aria-label="Chains">
            <div className="bp-section-head stage-band-head">
              <span className="section-index" aria-hidden="true">{showStompSection ? "03" : "02"}</span>
              <h2 className="bp-section-title">Chains</h2>
            </div>
            {chains.length === 0 ? (
              <p className="stage-empty-hint">
                No active FX chains — switch to Studio to add chains.
              </p>
            ) : (
              <div className="stage-chains-strip">
                {chains.map((c) => {
                  const lvl = chainLevels.get(c.id);
                  const meterPct = Math.min(100, Math.round(Math.sqrt(Number(lvl?.level ?? 0)) * 100));
                  const live = !c.inputMuted && !c.muted;
                  const chainColor = snippetColor(c.color);
                  return (
                    <div
                      key={c.id}
                      className={`stage-chain-strip ${live ? "is-live" : "is-muted"} ${chainColor ? "has-chain-color" : ""}`}
                      style={chainColor ? { "--chain-accent": chainColor.main, "--chain-accent-soft": chainColor.soft } : undefined}
                    >
                      <div className="stage-chain-strip-head">
                        <span className="stage-chain-name-wrap">
                          {chainColor ? (
                            <span
                              className="stage-chain-color-dot"
                              style={{ background: chainColor.main }}
                              title={`${c.name}: ${chainColor.label}`}
                              aria-hidden="true"
                            />
                          ) : null}
                          <span className="stage-chain-name">{c.name}</span>
                        </span>
                        <span className="stage-chain-flags">
                          {c.muted ? "MUTED" : (c.inputMuted ? "TRAILS" : "ON")}
                          {c.wantsMidi ? " · MIDI" : ""}
                        </span>
                      </div>
                      <div className="stage-chain-meter-track">
                        <div className="stage-chain-meter-fill" style={{ width: `${meterPct}%` }} />
                      </div>
                    </div>
                  );
                })}
              </div>
            )}
          </section>

          {/* 04 · Live Rigs (Edit mode) */}
          {editMode ? (
            <section className="stage-band" aria-label="Saved Live Rigs">
              <div className="bp-section-head stage-band-head">
                <span className="section-index" aria-hidden="true">04</span>
                <h2 className="bp-section-title">Live Rigs</h2>
                {activeSong && activeRigId ? (
                  <button type="button" className="stage-mini-btn" onClick={handleLinkRigToSong}>
                    Link "{activeRigName || activeRigId}" → "{activeSong.name}"
                  </button>
                ) : null}
              </div>

              <div className="stage-rig-save-row">
                <input
                  type="text"
                  placeholder={activeRigName ? `Rig name (default: ${activeRigName})` : "New Live Rig name…"}
                  value={rigNameDraft}
                  onChange={(e) => setRigNameDraft(e.target.value)}
                  maxLength={80}
                />
                <button type="button" className="btn btn-primary btn-sm" onClick={handleSaveRig}>
                  Save Rig
                </button>
              </div>

              {rigs.length > 0 ? (
                <div className="stage-rig-list">
                  {rigs.map((r) => (
                    <div key={r.id} className={`stage-rig-item ${r.id === activeRigId ? "is-active" : ""}`}>
                      <span className="stage-rig-item-label">
                        <strong>{r.name}</strong>
                        <span className="stage-rig-item-counts">
                          {r.sceneCount} scenes · {r.stompboxCount} stomps
                        </span>
                      </span>
                      <span className="stage-rig-item-actions">
                        <button
                          type="button"
                          className="stage-mini-btn"
                          onClick={() => {
                            setConfirmDeleteRigId("");
                            emit(FRONTEND_EVENTS.liveLoadRig, { id: r.id });
                          }}
                        >
                          Load
                        </button>
                        {confirmDeleteRigId === r.id ? (
                          <button
                            type="button"
                            className="stage-mini-btn is-danger is-confirm"
                            onClick={() => {
                              setConfirmDeleteRigId("");
                              emit(FRONTEND_EVENTS.liveDeleteRig, { id: r.id });
                            }}
                          >
                            Confirm?
                          </button>
                        ) : (
                          <button
                            type="button"
                            className="stage-mini-btn is-danger"
                            onClick={() => setConfirmDeleteRigId(r.id)}
                          >
                            Delete
                          </button>
                        )}
                      </span>
                    </div>
                  ))}
                </div>
              ) : (
                <p className="stage-empty-hint">
                  No saved Rigs yet — save your current chains, scenes, and stompboxes above.
                </p>
              )}
            </section>
          ) : null}
        </div>

        {/* Optional Stage Song Chart */}
        {activeSong ? (
          <aside className="stage-song-panel" aria-label="Song chart">
            <div className="stage-song-head">
              <h2>{activeSong.name}</h2>
              <span className="stage-song-meta">
                {Math.round(activeSong.bpm)} BPM · {activeSong.numerator}/{activeSong.denominator}
              </span>
            </div>
            <div className="stage-song-sections">
              {(activeSong.sections || []).map((sec) => (
                <div key={sec.id} className="stage-song-section">
                  <div className="stage-song-section-title">
                    {sec.name} <span>({sec.bars} bars)</span>
                  </div>
                  {Array.isArray(sec.chords) && sec.chords.length > 0 ? (
                    <div className="stage-song-chords">
                      {sec.chords.map((ch, i) => (
                        <span key={i} className="stage-chord-chip">
                          {ch.symbol}
                        </span>
                      ))}
                    </div>
                  ) : null}
                  {sec.lyrics ? (
                    <pre className="stage-song-lyrics">{sec.lyrics}</pre>
                  ) : null}
                </div>
              ))}
            </div>
          </aside>
        ) : null}
      </div>
    </main>
  );
}
