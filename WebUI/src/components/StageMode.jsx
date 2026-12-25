import { useEffect, useMemo, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { LevelMeter } from "./LevelMeter";

const MAX_SCENES = 8;
const MAX_STOMPBOXES = 8;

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
        {learning ? "Press pedal…" : "Learn"}
      </button>
    </span>
  );
}

export function StageMode({
  liveState,
  transport,
  songs,
  onExit,
  onOpenTuner,
  onResetClip,
}) {
  const [editMode, setEditMode] = useState(false);
  const [rigNameDraft, setRigNameDraft] = useState("");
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

  const chainLevels = useMemo(() => {
    const map = new Map();
    for (const c of Array.isArray(transport?.chainLevels) ? transport.chainLevels : []) {
      map.set(c.id, c);
    }
    return map;
  }, [transport?.chainLevels]);

  useEffect(() => {
    emit(FRONTEND_EVENTS.getLiveState);
  }, []);

  useEffect(() => {
    const onKey = (e) => {
      if (e.key === "Escape") {
        if (learnAction) {
          emit(FRONTEND_EVENTS.liveMidiLearnCancel);
        } else if (editingSceneIdx !== null) {
          setEditingSceneIdx(null);
        } else if (!editMode) {
          onExit?.();
        }
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [learnAction, editingSceneIdx, editMode, onExit]);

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

  return (
    <main className={`stage-shell ${editMode ? "is-edit" : "is-perform"}`}>
      <header className="stage-topbar">
        <div className="stage-title-block">
          <span className="stage-kicker">STAGE MODE</span>
          <div className="stage-now-playing">
            <h1 className="stage-heading">
              {activeSong ? activeSong.name : (activeRigName || "Live Rig")}
            </h1>
            {activeSong && activeRigName ? (
              <span className="stage-sub-pill">Rig: {activeRigName}</span>
            ) : null}
          </div>
        </div>

        <div className="stage-nav-group">
          <button
            type="button"
            className="btn btn-sm"
            onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "song", delta: -1 })}
            title="Previous song or rig"
          >
            ← Prev
          </button>
          <MidiLearnPill action="song:prev" bindings={bindings} learnAction={learnAction} editMode={editMode} />
          {songList.length > 0 ? (
            <select
              className="stage-song-select"
              value={activeSongIndex >= 0 ? String(activeSongIndex) : ""}
              onChange={(e) => emit(FRONTEND_EVENTS.liveSelectSong, {
                index: e.target.value === "" ? -1 : Number(e.target.value),
              })}
              aria-label="Active stage song"
            >
              <option value="">Standalone Rig</option>
              {songList.map((s, idx) => (
                <option key={s.id} value={String(idx)}>
                  {idx + 1}. {s.name} ({Math.round(s.bpm)} BPM)
                </option>
              ))}
            </select>
          ) : null}
          <button
            type="button"
            className="btn btn-sm"
            onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "song", delta: 1 })}
            title="Next song or rig"
          >
            Next →
          </button>
          <MidiLearnPill action="song:next" bindings={bindings} learnAction={learnAction} editMode={editMode} />
        </div>

        <div className="stage-status-cluster">
          <div className="stage-bpm-readout" title="Current tempo and MIDI clock state">
            <span className="stage-bpm-num">{bpmDisplay}</span>
            <span className="stage-bpm-unit">BPM</span>
            <span className={`stage-clock-pill ${clockOn ? "is-live" : ""}`}>
              {clockOn ? "CLK ON" : "CLK OFF"}
            </span>
          </div>

          <div className="stage-meters">
            <LevelMeter
              label="IN"
              level={Number(transport?.inputLevel ?? 0)}
              peak={Number(transport?.inputPeak ?? 0)}
              clipped={Boolean(transport?.inputClipped)}
              onResetClip={() => onResetClip?.("input")}
            />
            <LevelMeter
              label="OUT"
              level={Number(transport?.outputLevel ?? 0)}
              peak={Number(transport?.outputPeak ?? 0)}
              clipped={Boolean(transport?.outputClipped)}
              onResetClip={() => onResetClip?.("output")}
            />
          </div>

          <button
            type="button"
            className={`btn btn-sm ${transport?.tunerOpen ? "btn-primary" : ""}`}
            onClick={onOpenTuner}
            title="Open stage tuner"
          >
            Tuner
          </button>
          <button
            type="button"
            className={`btn btn-sm ${editMode ? "btn-primary" : ""}`}
            onClick={() => {
              if (editMode && learnAction) emit(FRONTEND_EVENTS.liveMidiLearnCancel);
              setEditMode((v) => !v);
            }}
            aria-pressed={editMode}
            title={editMode ? "Lock into Perform mode" : "Unlock to edit Scenes, Rigs, Stompboxes and MIDI Learn"}
          >
            {editMode ? "Done Editing" : "Edit Rig"}
          </button>
          <button type="button" className="btn btn-ghost btn-sm" onClick={onExit}>
            Exit Stage
          </button>
        </div>
      </header>

      <div className={`stage-body ${activeSong ? "has-song" : ""}`}>
        <div className="stage-main-col">
          {/* Scene Pads */}
          <section className="stage-section">
            <div className="stage-section-head">
              <h2>Scenes</h2>
              <div className="stage-scene-nav">
                <button
                  type="button"
                  className="btn btn-ghost btn-sm"
                  onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: -1 })}
                  disabled={scenes.length === 0}
                >
                  ← Prev Scene
                </button>
                <MidiLearnPill action="scene:prev" bindings={bindings} learnAction={learnAction} editMode={editMode} />
                <button
                  type="button"
                  className="btn btn-ghost btn-sm"
                  onClick={() => emit(FRONTEND_EVENTS.liveNavigate, { target: "scene", delta: 1 })}
                  disabled={scenes.length === 0}
                >
                  Next Scene →
                </button>
                <MidiLearnPill action="scene:next" bindings={bindings} learnAction={learnAction} editMode={editMode} />
              </div>
            </div>

            <div className="stage-scene-grid">
              {Array.from({ length: MAX_SCENES }, (_, idx) => {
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
                      <span className="stage-pad-num">{idx + 1}</span>
                      <MidiLearnPill action={action} bindings={bindings} learnAction={learnAction} editMode={editMode} />
                    </div>
                    <div className="stage-pad-name">
                      {scene ? scene.name : (editMode ? "Click to capture" : "Empty")}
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
                            PC {scene.drumPcProgram} (Ch{scene.drumPcChannel})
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
                          title="Overwrite this scene with the current chain states"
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

            {editMode && editingSceneIdx !== null ? (
              <div className="stage-edit-card">
                <h3>Scene {editingSceneIdx + 1} Settings</h3>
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
                    Scene BPM (blank = keep)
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
                    Save Scene Settings
                  </button>
                  <button type="button" className="btn btn-ghost btn-sm" onClick={() => setEditingSceneIdx(null)}>
                    Cancel
                  </button>
                </div>
              </div>
            ) : null}
          </section>

          {/* Stompboxes */}
          <section className="stage-section">
            <div className="stage-section-head">
              <h2>Stompboxes</h2>
            </div>
            {stompboxes.length === 0 && !editMode ? (
              <p className="stage-empty-hint">No stompboxes configured. Click Edit Rig to add chain or slot toggles.</p>
            ) : (
              <div className="stage-stomp-row">
                {stompboxes.map((st, idx) => (
                  <div
                    key={idx}
                    role="button"
                    tabIndex={0}
                    className={`stage-stomp-pad ${st.active ? "is-on" : ""}`}
                    onClick={() => emit(FRONTEND_EVENTS.liveToggleStompbox, { index: idx })}
                    onKeyDown={(e) => {
                      if (e.key === "Enter" || e.key === " ") {
                        e.preventDefault();
                        emit(FRONTEND_EVENTS.liveToggleStompbox, { index: idx });
                      }
                    }}
                  >
                    <span className={`stage-stomp-led ${st.active ? "is-on" : ""}`} aria-hidden="true" />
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
                      >
                        ×
                      </button>
                    ) : null}
                  </div>
                ))}
              </div>
            )}

            {editMode && stompboxes.length < MAX_STOMPBOXES && chains.length > 0 ? (
              <div className="stage-edit-card stage-stomp-add">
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

          {/* Live Chain Status Strip */}
          <section className="stage-section">
            <div className="stage-section-head">
              <h2>Chains</h2>
            </div>
            <div className="stage-chains-strip">
              {chains.map((c) => {
                const lvl = chainLevels.get(c.id);
                const meterPct = Math.min(100, Math.round(Math.sqrt(Number(lvl?.level ?? 0)) * 100));
                const live = !c.inputMuted && !c.muted;
                return (
                  <div key={c.id} className={`stage-chain-pill ${live ? "is-live" : "is-muted"}`}>
                    <div className="stage-chain-pill-head">
                      <span className="stage-chain-name">{c.name}</span>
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
          </section>

          {/* Rig Manager (Edit mode) */}
          {editMode ? (
            <section className="stage-section stage-edit-card">
              <div className="stage-section-head">
                <h2>Saved Live Rigs</h2>
                {activeSong && activeRigId ? (
                  <button type="button" className="btn btn-sm" onClick={handleLinkRigToSong}>
                    Link "{activeRigName || activeRigId}" to "{activeSong.name}"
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
                      <span>
                        <strong>{r.name}</strong> · {r.sceneCount} scenes · {r.stompboxCount} stomps
                      </span>
                      <span className="stage-rig-item-actions">
                        <button
                          type="button"
                          className="btn btn-sm"
                          onClick={() => emit(FRONTEND_EVENTS.liveLoadRig, { id: r.id })}
                        >
                          Load
                        </button>
                        <button
                          type="button"
                          className="btn btn-sm btn-danger"
                          onClick={() => emit(FRONTEND_EVENTS.liveDeleteRig, { id: r.id })}
                        >
                          Delete
                        </button>
                      </span>
                    </div>
                  ))}
                </div>
              ) : (
                <p className="stage-empty-hint">No saved Rigs yet — save your current chains, scenes, and stompboxes above.</p>
              )}
            </section>
          ) : null}
        </div>

        {/* Optional Stage Song Chart */}
        {activeSong ? (
          <aside className="stage-song-panel">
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
