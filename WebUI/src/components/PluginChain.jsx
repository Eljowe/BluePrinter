import { useEffect, useRef, useState } from "react";
import { FRONTEND_EVENTS, emit } from "../bridge";
import { SNIPPET_COLORS, snippetColor } from "../utils";
import { LevelMeter } from "./LevelMeter";
import { Knob } from "./controls";
import {
  IconArrowDown,
  IconArrowUp,
  IconChevronDown,
  IconChevronRight,
  IconEdit,
  IconGrip,
  IconPlus,
  IconScan,
  IconTrash,
  IconX,
} from "./icons";

function basename(path) {
  if (!path) return "";
  const parts = String(path).split(/[\\/]/);
  return parts[parts.length - 1] || String(path);
}

// Mirrors ChainPreset::sanitisePresetFileName so the collision check uses the
// same key the backend writes to disk (distinct display names can collapse to
// one stem). Keep in step with Source/ChainPreset.cpp.
const PRESET_RESERVED = new Set([
  "CON", "PRN", "AUX", "NUL",
  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
  "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
]);

function toPresetStem(name) {
  let out = "";
  for (const ch of String(name)) {
    if (ch.charCodeAt(0) < 32) continue;
    if ('<>:"/\\|?*'.includes(ch)) continue;
    out += ch;
  }
  out = out.trim().replace(/\.+$/, "");
  if (!out) out = "preset";
  if (PRESET_RESERVED.has(out.toUpperCase())) out = `_${out}`;
  return out.slice(0, 120);
}

function sortedNumbers(values) {
  return [...new Set(values.filter((v) => Number.isFinite(Number(v))).map(Number))].sort((a, b) => a - b);
}

const ALL_MIDI_CHANNELS = Array.from({ length: 16 }, (_, i) => i + 1);

// One row in the chain list. Rendered for every chain panel.
function ChainSlotRow({ chain, slot, index, openEditors, onBypassToggle, onRemove, onOpenEditor, onCloseEditor, onMove }) {
  const editorOpen = openEditors.some((e) => e && e.chain === chain && e.index === index);
  return (
    <li
      key={`${slot.path || slot.name || "slot"}-${index}`}
      className={`fx-slot ${slot.bypassed ? "is-bypassed" : ""}`}
      draggable
      onDragStart={(event) => {
        event.dataTransfer.effectAllowed = "move";
        event.dataTransfer.setData("text/x-fx-slot", String(index));
      }}
      onDragOver={(event) => {
        if (event.dataTransfer.types.includes("text/x-fx-slot")) {
          event.preventDefault();
          event.dataTransfer.dropEffect = "move";
          event.currentTarget.classList.add("is-drop-target");
        }
      }}
      onDragLeave={(event) => {
        event.currentTarget.classList.remove("is-drop-target");
      }}
      onDrop={(event) => {
        event.currentTarget.classList.remove("is-drop-target");
        const raw = event.dataTransfer.getData("text/x-fx-slot");
        if (raw === "") return;
        const from = Number.parseInt(raw, 10);
        if (Number.isNaN(from)) return;
        onMove(from, index);
      }}
      onDragEnd={(event) => {
        event.currentTarget.classList.remove("is-drop-target");
      }}
    >
      <span className="fx-slot-handle" title="Drag to reorder" aria-hidden="true">
        <IconGrip size={14} />
      </span>
      <span className="fx-slot-index">{index + 1}</span>
      <div className="fx-slot-info">
        <span className="fx-slot-name" title={slot.path || ""}>
          {slot.name || basename(slot.path) || "Unknown plugin"}
        </span>
        <span className="fx-slot-path">{basename(slot.path)}</span>
      </div>
      <div className="fx-slot-controls">
        <button
          type="button"
          className="icon-btn"
          onClick={() => onMove(index, index - 1)}
          disabled={index === 0}
          title="Move this plugin earlier in the chain"
          aria-label="Move up"
        >
          <IconArrowUp size={13} />
        </button>
        <button
          type="button"
          className="icon-btn"
          onClick={() => onMove(index, index + 1)}
          disabled={false /* bounds are checked inside onMove with the real slot length */}
          title="Move this plugin later in the chain"
          aria-label="Move down"
        >
          <IconArrowDown size={13} />
        </button>
        <button
          type="button"
          className={`fx-power ${slot.bypassed ? "is-off" : "is-on"}`}
          onClick={() => onBypassToggle(index, slot.bypassed)}
          title={slot.bypassed ? "Bypassed — click to enable" : "Enabled — click to bypass"}
          aria-pressed={!slot.bypassed}
        >
          {slot.bypassed ? "Off" : "On"}
        </button>
        <button
          type="button"
          className={`icon-btn ${editorOpen ? "is-active" : ""}`}
          onClick={() => (editorOpen ? onCloseEditor(index) : onOpenEditor(index))}
          title={editorOpen
            ? "Close the plugin's native editor window"
            : "Open the plugin's native editor in a separate window"}
          aria-label={editorOpen ? "Close editor" : "Open editor"}
          aria-pressed={editorOpen}
        >
          <IconEdit size={13} />
        </button>
        <button
          type="button"
          className="icon-btn icon-btn-danger"
          onClick={() => onRemove(index)}
          title="Remove this plugin from the chain"
          aria-label="Remove plugin"
        >
          <IconX size={13} />
        </button>
      </div>
    </li>
  );
}

// Per-chain named presets (0033). A small inline menu: Save as… (with an
// inline name field and overwrite confirmation — WebView2 doesn't show
// native prompt/confirm dialogs), and a load/rename/delete list. All
// confirmations are inline too.
function ChainPresetMenu({ chain, presets, hasContent, busy }) {
  const [open, setOpen] = useState(false);
  const [mode, setMode] = useState(null); // "save" | "rename"
  const [draft, setDraft] = useState("");
  const [renameTarget, setRenameTarget] = useState(null);
  const [confirm, setConfirm] = useState(null);
  const [error, setError] = useState("");

  const reset = () => {
    setMode(null);
    setDraft("");
    setRenameTarget(null);
    setConfirm(null);
    setError("");
  };

  const stem = (value) => toPresetStem(value).toLowerCase();
  const nameClash = (name, ignoreFile) => presets.some(
    (p) => p.file !== ignoreFile && (p.file || "").toLowerCase() === stem(name),
  );

  const beginSave = () => {
    if (busy) return;
    setMode("save");
    setDraft("");
    setConfirm(null);
    setError("");
  };

  const commitSave = () => {
    const name = draft.trim();
    if (!name) { setError("Enter a preset name."); return; }
    if (nameClash(name)) { setConfirm({ kind: "overwrite-save", name }); return; }
    emit(FRONTEND_EVENTS.saveChainPreset, { chain, name, overwrite: false });
    reset();
  };

  const beginRename = (preset) => {
    setMode("rename");
    setRenameTarget(preset);
    setDraft(preset.name || "");
    setConfirm(null);
    setError("");
  };

  const commitRename = () => {
    const name = draft.trim();
    if (!name) { setError("Enter a preset name."); return; }
    if (nameClash(name, renameTarget?.file)) { setConfirm({ kind: "overwrite-rename", name }); return; }
    emit(FRONTEND_EVENTS.renameChainPreset, { file: renameTarget.file, name, overwrite: false });
    reset();
  };

  const requestLoad = (preset) => {
    if (hasContent) { setConfirm({ kind: "replace", preset }); return; }
    emit(FRONTEND_EVENTS.loadChainPreset, { chain, file: preset.file });
    reset();
    setOpen(false);
  };

  const commitConfirm = () => {
    if (!confirm) return;
    if (confirm.kind === "overwrite-save")
      emit(FRONTEND_EVENTS.saveChainPreset, { chain, name: confirm.name.trim(), overwrite: true });
    else if (confirm.kind === "overwrite-rename")
      emit(FRONTEND_EVENTS.renameChainPreset, { file: renameTarget.file, name: confirm.name.trim(), overwrite: true });
    else if (confirm.kind === "replace")
      emit(FRONTEND_EVENTS.loadChainPreset, { chain, file: confirm.preset.file });
    else if (confirm.kind === "delete")
      emit(FRONTEND_EVENTS.deleteChainPreset, { file: confirm.preset.file });
    reset();
    setOpen(false);
  };

  return (
    <details
      className="fx-presets"
      open={open}
      onToggle={(e) => setOpen(e.currentTarget.open)}
    >
      <summary title="Save and recall this chain's plugin rig">Presets</summary>
      <div className="fx-presets-panel">
        {confirm ? (
          <div className="fx-presets-confirm" role="alertdialog" aria-label="Confirm preset action">
            <span>
              {confirm.kind === "replace"
                ? `Replace this chain's plugins with "${confirm.preset.name}"?`
                : confirm.kind === "delete"
                  ? `Delete preset "${confirm.preset.name}"?`
                  : `A preset named "${confirm.name}" already exists. Overwrite it?`}
            </span>
            <div className="fx-presets-confirm-actions">
              <button type="button" className="btn btn-sm" autoFocus onClick={commitConfirm}>
                {confirm.kind === "delete" ? "Delete" : "Confirm"}
              </button>
              <button type="button" className="btn btn-ghost btn-sm" onClick={() => setConfirm(null)}>Cancel</button>
            </div>
          </div>
        ) : mode ? (
          <div className="fx-presets-save">
            <input
              type="text"
              className="fx-presets-input"
              autoFocus
              value={draft}
              placeholder={mode === "rename" ? "New name" : "Preset name"}
              onChange={(e) => { setDraft(e.target.value); setError(""); }}
              onKeyDown={(e) => {
                if (e.key === "Enter") (mode === "rename" ? commitRename : commitSave)();
                if (e.key === "Escape") reset();
              }}
            />
            <button type="button" className="btn btn-sm" onClick={mode === "rename" ? commitRename : commitSave}>
              {mode === "rename" ? "Rename" : "Save"}
            </button>
            <button type="button" className="btn btn-ghost btn-sm" onClick={reset}>Cancel</button>
            {error ? <span className="fx-presets-error">{error}</span> : null}
          </div>
        ) : (
          <button
            type="button"
            className="btn btn-sm"
            onClick={beginSave}
            disabled={busy}
            title={busy ? "Wait for the chain to finish restoring" : "Save this rig as a named preset"}
          >
            Save as…
          </button>
        )}

        {presets.length === 0 ? (
          <p className="fx-presets-empty">No presets yet.</p>
        ) : (
          <ul className="fx-presets-list">
            {presets.map((p) => (
              <li key={p.file}>
                <span className="fx-presets-name" title={p.name}>{p.name}</span>
                <button
                  type="button"
                  className="fx-presets-action"
                  onClick={() => requestLoad(p)}
                  title={`Load "${p.name}" into this chain`}
                >
                  Load
                </button>
                <button
                  type="button"
                  className="icon-btn"
                  onClick={() => beginRename(p)}
                  aria-label={`Rename ${p.name}`}
                  title="Rename"
                >
                  <IconEdit size={12} />
                </button>
                <button
                  type="button"
                  className="icon-btn icon-btn-danger"
                  onClick={() => setConfirm({ kind: "delete", preset: p })}
                  aria-label={`Delete ${p.name}`}
                  title="Delete"
                >
                  <IconTrash size={12} />
                </button>
              </li>
            ))}
          </ul>
        )}
      </div>
    </details>
  );
}

// One chain panel. The "chain" prop is the stable chain id; the parent
// passes closure factories so every action carries the chain id.
function ChainPanel({
  chain,
  chainIndex = 0,
  numChains = 1,
  name,
  color,
  inputs,
  outputChannelOffset,
  wantsMidi,
  recordOnCapture,
  volume,
  muted,
  monitorSolo,
  monitorMuted,
  midiChannels,
  midiInputDevice = "",
  midiInputDevices = [],
  slots,
  pending,
  available,
  openEditors,
  scanning,
  inputChannels,
  outputChannels,
  levels,
  onAdd,
  onPickFile,
  onBypassToggle,
  onRemove,
  onOpenEditor,
  onCloseEditor,
  onMove,
  onRemoveChain,
  presets,
  restoring,
}) {
  const [showAvailable, setShowAvailable] = useState(false);
  const [showMidiChannels, setShowMidiChannels] = useState(false);
  const [nameDraft, setNameDraft] = useState(name);
  // Optimistic drafts for the continuous/high-frequency controls. The
  // backend does not round-trip a chain snapshot for volume/mute (that
  // snapshot serializes every plugin's state, which made the knob
  // laggy), so these mirrors are the source of truth between backend
  // pushes.
  const [volumeDraft, setVolumeDraft] = useState(volume);
  const [mutedDraft, setMutedDraft] = useState(muted);
  const [soloDraft, setSoloDraft] = useState(monitorSolo);
  const [monitorMutedDraft, setMonitorMutedDraft] = useState(monitorMuted);
  const [colorDraft, setColorDraft] = useState(color || "");
  const [showColorPicker, setShowColorPicker] = useState(false);
  const colorPopRef = useRef(null);

  // Keep the drafts in sync when the backend pushes a snapshot, unless
  // the user is actively interacting.
  useEffect(() => {
    setNameDraft(name);
  }, [name]);
  useEffect(() => {
    setVolumeDraft(volume);
  }, [volume]);
  useEffect(() => {
    setMutedDraft(muted);
  }, [muted]);
  useEffect(() => {
    setSoloDraft(monitorSolo);
  }, [monitorSolo]);
  useEffect(() => {
    setMonitorMutedDraft(monitorMuted);
  }, [monitorMuted]);
  useEffect(() => {
    setColorDraft(color || "");
  }, [color]);

  // Close the colour popover on an outside pointerdown (capture phase).
  useEffect(() => {
    if (!showColorPicker) return undefined;
    const onPointerDown = (e) => {
      if (!colorPopRef.current?.contains(e.target)) setShowColorPicker(false);
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    return () => document.removeEventListener("pointerdown", onPointerDown, true);
  }, [showColorPicker]);

  const pickColor = (next) => {
    setColorDraft(next);
    setShowColorPicker(false);
    emit(FRONTEND_EVENTS.setChainColor, { chain, color: next });
  };
  const chainColor = snippetColor(colorDraft);

  const toggleMidi = (enabled) => emit(FRONTEND_EVENTS.setVst3MidiPass, { chain, enabled });
  const toggleRecord = (enabled) => emit(FRONTEND_EVENTS.setChainRecord, { chain, enabled });
  const toggleMute = (nextMuted) => {
    setMutedDraft(nextMuted);
    emit(FRONTEND_EVENTS.setChainMute, { chain, muted: nextMuted });
  };
  const changeVolume = (next) => {
    setVolumeDraft(next);
    emit(FRONTEND_EVENTS.setChainVolume, { chain, volume: next });
  };
  const toggleSolo = (nextSolo) => {
    setSoloDraft(nextSolo);
    emit(FRONTEND_EVENTS.setChainMonitorSolo, { chain, solo: nextSolo });
  };
  const toggleMonitorMute = (nextMuted) => {
    setMonitorMutedDraft(nextMuted);
    emit(FRONTEND_EVENTS.setChainMonitorMute, { chain, muted: nextMuted });
  };

  const toggleInput = (ch) => {
    const set = new Set(inputs);
    if (set.has(ch)) set.delete(ch);
    else set.add(ch);
    emit(FRONTEND_EVENTS.setChainInputs, { chain, inputs: sortedNumbers([...set]) });
  };

  const changeOutputOffset = (offset) => {
    emit(FRONTEND_EVENTS.setChainOutput, { chain, outputOffset: Number(offset) || 0 });
  };

  const toggleMidiChannel = (ch) => {
    const set = new Set(midiChannels);
    if (set.has(ch)) set.delete(ch);
    else set.add(ch);
    emit(FRONTEND_EVENTS.setChainMidiChannels, { chain, channels: sortedNumbers([...set]) });
  };

  const setAllMidiChannels = (on) => {
    emit(FRONTEND_EVENTS.setChainMidiChannels, {
      chain,
      channels: on ? ALL_MIDI_CHANNELS : [],
    });
  };

  // Standalone per-device MIDI routing: "" = All MIDI Devices, otherwise
  // the named physical input device (see the device <select> by the Ch
  // button). Only offered when more than one device is enabled.
  const changeMidiInputDevice = (device) => {
    emit(FRONTEND_EVENTS.setChainMidiInputDevice, { chain, device });
  };

  const commitName = () => {
    const trimmed = nameDraft.trim();
    if (trimmed && trimmed !== name) emit(FRONTEND_EVENTS.renameChain, { chain, name: trimmed });
  };

  const moveChain = (delta) => emit(FRONTEND_EVENTS.moveChain, { chain, delta });

  const channelCount = Math.min(Math.max(1, Number(inputChannels) || 1), 32);
  const outChannelCount = Math.min(Math.max(1, Number(outputChannels) || 2), 32);
  const outputPairs = [];
  for (let off = 0; off < outChannelCount; off += 2) {
    const end = Math.min(off + 2, outChannelCount);
    outputPairs.push({
      offset: off,
      label: end > off + 1 ? `${off + 1}-${end}` : `${off + 1}`,
    });
  }
  const activeOutputOffset = outputPairs.some((p) => p.offset === outputChannelOffset)
    ? outputChannelOffset
    : 0;
  const midiCount = midiChannels.length;

  const inputLabel = inputs.length === 0
    ? "no audio in"
    : `in ${sortedNumbers(inputs).map((i) => i + 1).join("+")}`;
  const midiLabel = !wantsMidi ? "no MIDI"
    : midiCount >= 16 ? "all MIDI"
    : midiCount === 0 ? "MIDI none"
    : `MIDI ${sortedNumbers(midiChannels).join(",")}`;

  const midiDeviceValue = typeof midiInputDevice === "string" ? midiInputDevice : "";
  const midiDeviceMissing = midiDeviceValue !== "" && !midiInputDevices.includes(midiDeviceValue);
  const totalPlugins = slots.length + pending;
  const pluginLabel = pending > 0
    ? `${totalPlugins} plugin${totalPlugins === 1 ? "" : "s"} restoring…`
    : slots.length === 0 ? "no plugins"
    : `${slots.length} plugin${slots.length === 1 ? "" : "s"}`;

  // Per-chain cost readout (0047). Only meaningful while at least one
  // non-bypassed plugin is loaded; a chain with no active plugins shows a
  // dash so the card never reports stale stats.
  const hasActivePlugins = slots.some((slot) => !slot.bypassed);
  const cpuFraction = Number(levels?.cpu);
  const latencyMs = Number(levels?.latencyMs);
  const latencySamples = Number(levels?.latencySamples);
  return (
    <div
      className={`fx-chain-panel ${mutedDraft ? "is-muted" : ""} ${soloDraft ? "is-solo" : ""} ${chainColor ? "has-chain-color" : ""}`.trim()}
      data-chain={chain}
      style={chainColor ? { "--chain-accent": chainColor.main, "--chain-accent-soft": chainColor.soft } : undefined}
    >
      {/* Row 1: Identity bar — colour dot, inline name, presets, add plugin, remove chain */}
      <header className="fx-strip-head">
        <div className="fx-chain-color-wrap" ref={colorPopRef}>
          <button
            type="button"
            className={`fx-chain-color-dot ${chainColor ? "has-color" : ""}`}
            style={chainColor ? { background: chainColor.main } : undefined}
            onClick={() => setShowColorPicker((v) => !v)}
            onKeyDown={(e) => { if (e.key === "Escape") setShowColorPicker(false); }}
            title={chainColor ? `Chain colour: ${chainColor.label} — click to change` : "Set chain colour"}
            aria-label={chainColor ? `Chain colour ${chainColor.label}` : "Set chain colour"}
            aria-haspopup="true"
            aria-expanded={showColorPicker}
          />
          {showColorPicker ? (
            <div className="fx-chain-color-popover" role="group" aria-label="Chain colour">
              {SNIPPET_COLORS.map((c) => (
                <button
                  key={c.key}
                  type="button"
                  className={`fx-chain-color-swatch ${colorDraft === c.key ? "is-active" : ""}`}
                  style={{ background: c.main }}
                  onClick={() => pickColor(c.key)}
                  title={`${c.label} colour`}
                  aria-label={`${c.label} colour`}
                  aria-pressed={colorDraft === c.key}
                />
              ))}
              <button
                type="button"
                className={`fx-chain-color-swatch fx-chain-color-clear ${!colorDraft ? "is-active" : ""}`}
                onClick={() => pickColor("")}
                title="No colour"
                aria-label="No colour"
                aria-pressed={!colorDraft}
              >
                ×
              </button>
            </div>
          ) : null}
        </div>
        <input
          type="text"
          className="fx-chain-name"
          value={nameDraft}
          onChange={(e) => setNameDraft(e.target.value)}
          onBlur={commitName}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") setNameDraft(name);
          }}
          title="Chain name"
          aria-label="Chain name"
        />
        <div className="fx-strip-head-actions">
          {numChains > 1 ? (
            <div className="fx-chain-reorder" role="group" aria-label="Reorder chain">
              <button
                type="button"
                className="icon-btn fx-chain-move-btn"
                onClick={() => moveChain(-1)}
                disabled={chainIndex <= 0}
                title="Move chain earlier"
                aria-label="Move chain earlier"
              >
                ←
              </button>
              <button
                type="button"
                className="icon-btn fx-chain-move-btn"
                onClick={() => moveChain(1)}
                disabled={chainIndex >= numChains - 1}
                title="Move chain later"
                aria-label="Move chain later"
              >
                →
              </button>
            </div>
          ) : null}
          <ChainPresetMenu
            chain={chain}
            presets={presets}
            hasContent={slots.length + pending > 0}
            busy={pending > 0 || restoring}
          />
          <button
            type="button"
            className="btn btn-sm fx-add-plugin-btn"
            onClick={onPickFile}
            title="Pick a .vst3 file to add"
            disabled={scanning}
          >
            <IconPlus size={12} />
            Plugin
          </button>
          <button
            type="button"
            className="icon-btn icon-btn-danger fx-remove-chain-btn"
            onClick={onRemoveChain}
            title="Remove this chain"
            aria-label="Remove chain"
          >
            <IconTrash size={13} />
          </button>
        </div>
      </header>

      {/* Row 2: Routing & Channel Strip Switches (In, MIDI/Ch | Rec, S, M, Mon) */}
      <div className="fx-strip-routing">
        <div className="fx-routing-left">
          <div className="fx-input-checks" title="Which input channels feed this chain">
            <span className="fx-input-checks-label">In</span>
            {Array.from({ length: channelCount }, (_, i) => i).map((ch) => (
              <button
                key={ch}
                type="button"
                className={`fx-input-chip ${inputs.includes(ch) ? "is-on" : ""}`}
                onClick={() => toggleInput(ch)}
                title={`Input channel ${ch + 1}`}
                aria-pressed={inputs.includes(ch)}
              >
                {ch + 1}
              </button>
            ))}
          </div>
          {outputPairs.length > 1 ? (
            <label className="fx-output-select-wrap" title="Hardware output pair for this chain's monitor signal (captures always print to stereo)">
              <span className="fx-input-checks-label">Out</span>
              <select
                className="fx-output-select"
                value={activeOutputOffset}
                onChange={(e) => changeOutputOffset(Number(e.target.value))}
                aria-label="Chain output channels"
              >
                {outputPairs.map((pair) => (
                  <option key={pair.offset} value={pair.offset}>{pair.label}</option>
                ))}
              </select>
            </label>
          ) : null}
          <button
            type="button"
            className={`fx-chip-btn ${wantsMidi ? "is-on" : ""}`}
            onClick={() => toggleMidi(!wantsMidi)}
            aria-pressed={wantsMidi}
            title="Pass MIDI to this chain's plugins"
          >
            MIDI
          </button>
          <button
            type="button"
            className={`fx-chip-btn ${showMidiChannels ? "is-on" : ""}`}
            onClick={() => setShowMidiChannels((v) => !v)}
            title={`MIDI channels (${midiLabel})`}
            aria-expanded={showMidiChannels}
          >
            Ch
          </button>
          {wantsMidi && midiInputDevices.length > 1 ? (
            <select
              className="fx-midi-device-select"
              value={midiDeviceValue}
              onChange={(e) => changeMidiInputDevice(e.target.value)}
              title="MIDI input device for this chain (standalone)"
              aria-label="Chain MIDI input device"
            >
              <option value="">All MIDI</option>
              {midiDeviceMissing ? (
                <option value={midiDeviceValue}>{midiDeviceValue} (not connected)</option>
              ) : null}
              {midiInputDevices.map((device) => (
                <option key={device} value={device}>{device}</option>
              ))}
            </select>
          ) : null}
        </div>

        <div className="fx-routing-right" role="group" aria-label="Chain mix flags">
          <button
            type="button"
            className={`fx-chip-btn fx-chip-btn--rec ${recordOnCapture ? "is-on" : ""}`}
            onClick={() => toggleRecord(!recordOnCapture)}
            aria-pressed={recordOnCapture}
            title="Record: include this chain's output in take and loop captures"
          >
            Rec
          </button>
          <button
            type="button"
            className={`fx-chip-btn fx-chip-btn--solo ${soloDraft ? "is-on" : ""}`}
            onClick={() => toggleSolo(!soloDraft)}
            aria-pressed={soloDraft}
            title="Solo in monitor (capture unchanged)"
          >
            S
          </button>
          <button
            type="button"
            className={`fx-chip-btn fx-chip-btn--mute ${mutedDraft ? "is-on" : ""}`}
            onClick={() => toggleMute(!mutedDraft)}
            aria-pressed={mutedDraft}
            title="Hard mute: exclude from both monitor and capture"
          >
            M
          </button>
          <button
            type="button"
            className={`fx-chip-btn fx-chip-btn--mon ${monitorMutedDraft ? "is-on" : ""}`}
            onClick={() => toggleMonitorMute(!monitorMutedDraft)}
            aria-pressed={monitorMutedDraft}
            title="Monitor mute: silence in monitor only (capture unchanged)"
          >
            Mon
          </button>
        </div>
      </div>

      {showMidiChannels ? (
        <div className="fx-midi-channels">
          <div className="fx-midi-channels-actions">
            <span className="fx-midi-channels-label">MIDI channels</span>
            <button type="button" className="fx-midi-channels-all" onClick={() => setAllMidiChannels(true)}>
              All
            </button>
            <button type="button" className="fx-midi-channels-all" onClick={() => setAllMidiChannels(false)}>
              None
            </button>
          </div>
          <div className="fx-midi-channel-grid">
            {ALL_MIDI_CHANNELS.map((ch) => (
              <button
                key={ch}
                type="button"
                className={`fx-midi-channel-chip ${midiChannels.includes(ch) ? "is-on" : ""}`}
                onClick={() => toggleMidiChannel(ch)}
                aria-pressed={midiChannels.includes(ch)}
              >
                {ch}
              </button>
            ))}
          </div>
        </div>
      ) : null}

      {/* Row 3: Compact Output Level + Meter + CPU/Latency Telemetry */}
      <div className="fx-strip-mix">
        <div className="fx-strip-vol">
          <Knob
            label="Vol"
            min={-60}
            max={12}
            value={volumeDraft}
            onChange={changeVolume}
            step="0.5"
            decimals={1}
            unit="dB"
            className="fx-volume-knob"
          />
          <span className="fx-strip-vol-readout">
            {volumeDraft.toFixed(1)}<i>dB</i>
          </span>
        </div>

        <div className="fx-chain-meter">
          <LevelMeter level={levels?.level ?? 0} peak={levels?.peak ?? 0} />
        </div>

        <div className="fx-strip-telemetry" aria-label="Chain processing cost">
          {hasActivePlugins ? (
            <>
              <span title="Chain CPU share">
                {Number.isFinite(cpuFraction) ? `${Math.round(cpuFraction * 100)}%` : "—"}
              </span>
              <span className="fx-strip-telemetry-sep" aria-hidden="true">·</span>
              <span title={`Latency: ${Number.isFinite(latencySamples) ? latencySamples : 0} samples`}>
                {Number.isFinite(latencyMs) ? `${latencyMs.toFixed(latencyMs >= 10 ? 1 : 2)}ms` : "—"}
              </span>
            </>
          ) : (
            <span className="fx-chain-cost-idle" title={pluginLabel}>{pluginLabel}</span>
          )}
        </div>
      </div>

      {/* Row 4: Plugin signal chain slots */}
      <div className="fx-strip-slots-wrap">
        {slots.length === 0 && pending === 0 ? (
          <p className="fx-chain-empty">
            No plugins — click <strong>+ Plugin</strong> or pick from Available below.
          </p>
        ) : slots.length === 0 ? (
          <p className="fx-chain-empty">
            Restoring {pending} plugin{pending === 1 ? "" : "s"}…
          </p>
        ) : (
          <ol className="fx-chain-slots">
            {slots.map((slot, index) => (
              <ChainSlotRow
                key={`${chain}-${slot.path || slot.name || "slot"}-${index}`}
                chain={chain}
                slot={slot}
                index={index}
                openEditors={openEditors}
                onBypassToggle={onBypassToggle}
                onRemove={onRemove}
                onOpenEditor={onOpenEditor}
                onCloseEditor={onCloseEditor}
                onMove={onMove}
              />
            ))}
          </ol>
        )}
      </div>

      {available.length > 0 ? (
        <div className="fx-available">
          <button
            type="button"
            className="fx-available-toggle"
            onClick={() => setShowAvailable((v) => !v)}
            aria-expanded={showAvailable}
          >
            {showAvailable ? <IconChevronDown size={13} /> : <IconChevronRight size={13} />}
            Available plugins
            <span className="fx-available-count">{available.length}</span>
          </button>
          {showAvailable ? (
            <ul className="fx-available-list">
              {available.map((p, i) => {
                // A plugin already in this chain is disabled: two
                // instances of the same .vst3 in one chain crash some
                // plugins (Neural DSP "X" amp sims). The same plugin is
                // still addable to other chains.
                const alreadyInChain = (slots || []).some((s) => s.path === p.path && (!p.pluginId || !s.pluginId || s.pluginId === p.pluginId));
                return (
                  <li key={`${chain}-${p.path || p.name}-${i}`}>
                    <button
                      type="button"
                      className={`fx-available-item${alreadyInChain ? " is-in-chain" : ""}`}
                      onClick={() => onAdd(p)}
                      disabled={alreadyInChain}
                      title={alreadyInChain ? "Already in this chain" : p.path || ""}
                    >
                      <span className="fx-available-name">{p.name || basename(p.path)}</span>
                      {alreadyInChain ? (
                        <span className="fx-available-meta">in this chain</span>
                      ) : p.manufacturer ? (
                        <span className="fx-available-meta">{p.manufacturer}</span>
                      ) : null}
                    </button>
                  </li>
                );
              })}
            </ul>
          ) : null}
        </div>
      ) : null}
    </div>
  );
}

export function PluginChain({ chainState, inputChannels, chainLevels, availablePlugins, defaultFolder, scanState, collapsed = false, onToggleCollapse }) {
  // The backend pushes a single snapshot. The shape is:
  //   {
  //     folder: "C:\\Program Files\\Common Files\\VST3",
  //     inputChannels: 4,
  //     chains: [
  //       { id, name, color, inputs: [0,1], wantsMidi, recordOnCapture,
  //         volume, muted, midiChannels: [1..16],
  //         slots: [{ path, bypassed, name }] },
  //       ...
  //     ],
  //     plugins:    [...],          // the folder scan result
  //     blocklist:  ["...\\Foo.vst3"],
  //     openEditors: [{ chain, index }, ...],
  //     restoreError: "...",
  //     restoring: false,
  //     chainPresets: [{ name, file }, ...]   // named rigs (0033)
  //   }
  // chainLevels (from the 30 Hz transport push) carries the live meters:
  //   [{ chain, level, peak }, ...]
  const chains = Array.isArray(chainState?.chains) ? chainState.chains : [];
  const midiInputDevices = Array.isArray(chainState?.midiInputDevices) ? chainState.midiInputDevices : [];
  const outputChannels = Math.max(1, Number(chainState?.outputChannels) || 2);
  const available = Array.isArray(availablePlugins) ? availablePlugins : [];
  const openEditors = Array.isArray(chainState?.openEditors) ? chainState.openEditors : [];
  const levels = Array.isArray(chainLevels) ? chainLevels : [];

  const scanning = Boolean(scanState?.active);
  const scanTotal = Number(scanState?.total ?? 0);
  const scanCurrent = Number(scanState?.current ?? 0);
  const scanFile = typeof scanState?.currentFile === "string" ? scanState.currentFile : "";
  const folderLabel = scanning
    ? scanTotal > 0
      ? `Scanning ${scanCurrent} / ${scanTotal}${scanFile ? ` — ${scanFile}` : ""}`
      : "Scanning…"
    : defaultFolder
      ? `Scanning: ${defaultFolder}`
      : "";

  // Ask the backend for the current chain snapshot once the WebView has
  // finished loading. Without this the UI is empty until the user mutates
  // a chain.
  useEffect(() => {
    emit(FRONTEND_EVENTS.getVst3Chain);
  }, []);

  // Per-action factories: each closure captures the chain id so the
  // caller doesn't have to remember it on every event.

  const makeAddHandlers = (chain) => ({
    onPickFile: () => emit(FRONTEND_EVENTS.addVst3, { chain }),
    onAdd: (plugin) => { if (plugin && plugin.path) emit(FRONTEND_EVENTS.addVst3, { chain, path: plugin.path, pluginId: plugin.pluginId || "" }); },
  });

  const makeBypassHandler = (chain) => (index, currentBypassed) =>
    emit(FRONTEND_EVENTS.setVst3Bypass, { chain, index, bypassed: !currentBypassed });

  const makeRemoveHandler = (chain) => (index) =>
    emit(FRONTEND_EVENTS.removeVst3, { chain, index });

  const makeOpenEditorHandler = (chain) => (index) =>
    emit(FRONTEND_EVENTS.openVst3Editor, { chain, index });

  const makeCloseEditorHandler = (chain) => (index) =>
    emit(FRONTEND_EVENTS.closeVst3Editor, { chain, index });

  const makeMoveHandler = (chain) => (slots) => (from, to) => {
    if (from === to) return;
    if (to < 0 || to >= slots.length) return;
    emit(FRONTEND_EVENTS.moveVst3, { chain, from, to });
  };

  const handleAddChain = () => emit(FRONTEND_EVENTS.addChain, {});
  const handleScanFolder = () => emit(FRONTEND_EVENTS.scanVst3Folder, {});

  const handleRemoveChain = (chain) => emit(FRONTEND_EVENTS.removeChain, { chain });

  return (
    <section className={`fx-chain ${collapsed ? "is-collapsed" : ""}`}>
      <header className="section-header">
        <div className="section-title">
          {onToggleCollapse ? (
            <button
              type="button"
              className="fx-collapse-toggle"
              aria-expanded={!collapsed}
              title={collapsed ? "Expand FX chains" : "Collapse FX chains"}
              onClick={onToggleCollapse}
            >
              {collapsed ? "▸" : "▾"}
            </button>
          ) : null}
          <span className="section-index" aria-hidden="true">03</span>
          <h2>FX chains</h2>
          <span className="section-count" title="Number of chains">{chains.length}</span>
          <p
            className={`fx-chain-folder ${scanning ? "is-scanning" : ""}`}
            title={scanning ? scanState?.folder || defaultFolder || "" : defaultFolder || ""}
          >
            {folderLabel}
          </p>
        </div>
        <div className="section-actions">
          <button
            type="button"
            className="btn btn-sm"
            onClick={handleScanFolder}
            title="Scan the default VST3 folder for installed plugins"
            disabled={scanning}
          >
            <IconScan size={13} />
            {scanning ? "Scanning…" : "Scan VST3 folder"}
          </button>
          <button
            type="button"
            className="btn btn-sm"
            onClick={handleAddChain}
            title="Add a new parallel chain"
          >
            <IconPlus size={13} />
            Add chain
          </button>
        </div>
      </header>

      <p className="fx-chain-help">
        Parallel chains — each processes its selected inputs and MIDI independently; toggle Record per chain to include it in captures.
      </p>

      {chains.length === 0 ? (
        <p className="fx-chain-empty">No chains yet. Use <strong>Add chain</strong> to process your signal.</p>
      ) : (
        <div className="fx-chain-panels">
              {chains.map((chain, chainIndex) => (
                <ChainPanel
                  key={chain.id}
                  chain={chain.id}
                  chainIndex={chainIndex}
                  numChains={chains.length}
                  name={chain.name}
                  color={chain.color || ""}
                  inputs={Array.isArray(chain.inputs) ? chain.inputs : [0, 1]}
                  outputChannelOffset={Number(chain.outputChannelOffset) || 0}
                  wantsMidi={chain.wantsMidi !== false}
                  recordOnCapture={chain.recordOnCapture !== false}
                  volume={Number.isFinite(Number(chain.volume)) ? Number(chain.volume) : 0}
                  muted={Boolean(chain.muted)}
                  monitorSolo={Boolean(chain.monitorSolo)}
                  monitorMuted={Boolean(chain.monitorMuted)}
                  midiChannels={Array.isArray(chain.midiChannels) ? chain.midiChannels : ALL_MIDI_CHANNELS}
                  midiInputDevice={typeof chain.midiInputDevice === "string" ? chain.midiInputDevice : ""}
                  midiInputDevices={midiInputDevices}
                  slots={Array.isArray(chain.slots) ? chain.slots : []}
                  pending={Number(chain.pending) || 0}
                  available={available}
                  openEditors={openEditors}
                  scanning={scanning}
                  inputChannels={inputChannels}
                  outputChannels={outputChannels}
                  levels={levels.find((l) => l && l.chain === chain.id)}
                  onPickFile={makeAddHandlers(chain.id).onPickFile}
                  onAdd={makeAddHandlers(chain.id).onAdd}
                  onBypassToggle={makeBypassHandler(chain.id)}
                  onRemove={makeRemoveHandler(chain.id)}
                  onOpenEditor={makeOpenEditorHandler(chain.id)}
                  onCloseEditor={makeCloseEditorHandler(chain.id)}
                  onMove={makeMoveHandler(chain.id)(Array.isArray(chain.slots) ? chain.slots : [])}
                  onRemoveChain={() => handleRemoveChain(chain.id)}
                  presets={Array.isArray(chainState?.chainPresets) ? chainState.chainPresets : []}
                  restoring={Boolean(chainState?.restoring)}
                />
              ))}
        </div>
      )}
    </section>
  );
}
