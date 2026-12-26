import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { Transport } from "./components/Transport";
import { HeaderControls } from "./components/HeaderControls";
import { SyncControls } from "./components/SyncControls";
import { PracticeTools } from "./components/PracticeTools";
import { useUiScale } from "./components/UiScale";
import { TakeReview } from "./components/TakeReview";
import { LibraryFolderRow } from "./components/LibraryFolderRow";
import { SnippetList } from "./components/SnippetList";
import { Notification } from "./components/Notification";
import { PluginChain } from "./components/PluginChain";
import { PluginManager } from "./components/PluginManager";
import { Looper } from "./components/Looper";
import { Song } from "./components/Song";
import { StageMode } from "./components/StageMode";
import { JamMode } from "./components/JamMode";
import { SplashScreen } from "./components/SplashScreen";
import { ErrorBoundary } from "./components/ErrorBoundary";
import { BACKEND_EVENTS, FRONTEND_EVENTS, emit, getInitialData, subscribe } from "./bridge";
import { SCALE_IDS, reconcileActiveTool } from "./utils";
import { barSamples, normaliseSong, totalBars } from "./songModel";
import iconUrl from "./icon.svg";
import { IconArrowDown, IconMoon, IconSun } from "./components/icons";

const PARAM_IDS = {
  input: "Gain",
  output: "PlaybackVolume",
};

// Clip-reset target -> transport state key.
const CLIP_KEYS = {
  input: "inputClipped",
  record: "recordClipped",
  output: "outputClipped",
  loop: "loopClipped",
};

// Splash timings: hold the branded splash for at least this long so a fast
// (chain-less) startup still feels intentional, then fade out over this.
const SPLASH_MIN_MS = 900;
const SPLASH_FADE_MS = 400;

// Which recording approach the tab bar shows: the one-shot take recorder,
// the looper, or the song planner. Persisted so the plugin reopens where you
// left off.
const RECORDING_MODE_KEY = "bp:recordingMode";
const RECORDING_MODES = ["take", "loop", "song"];

function readInitialRecordingMode() {
  try {
    const stored = localStorage.getItem(RECORDING_MODE_KEY);
    return stored === "loop" || stored === "song" ? stored : "take";
  } catch {
    return "take";
  }
}

// FX dock collapse (sticky workstation layout), persisted like the recording tab.
const FX_COLLAPSED_KEY = "bp:fxCollapsed";

function readInitialFxCollapsed() {
  try {
    return localStorage.getItem(FX_COLLAPSED_KEY) === "true";
  } catch {
    return false;
  }
}

// Song builder (0065): the active song id is a frontend choice, validated
// against each snippets payload (fallback: first song, else null).
const ACTIVE_SONG_KEY = "bp:activeSongId";

function readInitialActiveSongId() {
  try {
    return localStorage.getItem(ACTIVE_SONG_KEY) || null;
  } catch {
    return null;
  }
}

// Practice-scale choice (0053), persisted like the recording tab. Validated
// and exception-safe: a corrupt or unavailable localStorage falls back to
// C major rather than throwing during render.
const PRACTICE_SCALE_KEY = "bp:practiceScale";

function readInitialPractice() {
  try {
    const raw = localStorage.getItem(PRACTICE_SCALE_KEY);
    if (!raw) return { root: 0, scale: "major" };
    const parsed = JSON.parse(raw);
    const root = Number.isInteger(parsed?.root) && parsed.root >= 0 && parsed.root < 12 ? parsed.root : 0;
    const scale = SCALE_IDS.includes(parsed?.scale) ? parsed.scale : "major";
    return { root, scale };
  } catch {
    return { root: 0, scale: "major" };
  }
}

function persistPractice(root, scale) {
  try {
    localStorage.setItem(PRACTICE_SCALE_KEY, JSON.stringify({ root, scale }));
  } catch {
    /* storage unavailable — keep the in-memory choice only */
  }
}

function readInitialParameters() {
  const raw = getInitialData().parameters;
  const first = Array.isArray(raw) ? raw[0] : raw;
  if (!first) return { input: 0, output: 0 };
  return {
    input: Number(first.input ?? 0),
    output: Number(first.output ?? 0),
  };
}

function readInitialSnippets() {
  const raw = getInitialData().snippets;
  if (Array.isArray(raw)) return raw;
  if (raw && Array.isArray(raw.snippets)) return raw.snippets;
  return [];
}

function readInitialTagNames() {
  const raw = getInitialData().tagNames;
  if (raw && typeof raw === "object") return raw;
  return {};
}

function readInitialSetlists() {
  const raw = getInitialData().setlists;
  return Array.isArray(raw) ? raw : [];
}

function readInitialSongs() {
  const raw = getInitialData().songs;
  if (!Array.isArray(raw)) return [];
  return raw.map(normaliseSong).filter(Boolean);
}

function readInitialTransport() {
  const raw = getInitialData().transport;
  if (!raw) return {
    recording: false, recordingLength: 0, recordingSampleRate: 0,
    playingSnippetId: -1, playingPosition: 0,
    inputLevel: 0, inputPeak: 0,
    recordLevel: 0, recordPeak: 0,
    outputLevel: 0, outputPeak: 0,
    loopPlayLevel: 0, loopPlayPeak: 0,
    inputClipped: false, recordClipped: false, outputClipped: false, loopClipped: false,
    libraryFolder: "", lastSaveError: "",
    metronomeEnabled: true, bpm: 120, countInBeats: 4, loopLevel: 0, overdubLevel: 0, dryLevel: 0, clickDuringCapture: true,
    clipGuardEnabled: false, clipGuardCeiling: -1,
    timeSignatureNumerator: 4, timeSignatureDenominator: 4,
    clickPitch: 1000, clickAccentPitch: 1500, clickDecay: 90, clickVolume: 0.35, clickAccentVolume: 0.5, clickNoise: 0.1,
    clickLevel: 0, clickSubdivision: 0, clickAccents: [],
    midiClockEnabled: false, midiClockOnRecord: false, midiOutputDevice: "", midiOutputDeviceList: [],
    standalone: false, maximised: false,
    tunerOpen: false, tunerMonitorMute: false, tunerFrequency: 0, tunerConfidence: 0, tunerReferencePitch: 440, tunerNote: "", tunerCents: 0,
     preRollActive: false, transportPosition: 0,
     practiceRunning: false, practicePosition: 0,
     songPlaying: false, songPosition: 0, songSectionIndex: -1, songLoopSection: false, songCapture: null,
     takePending: false, takeLength: 0, takePlaying: false, takePosition: 0, takePeaks: [], takes: [], selectedTakeId: -1,
     takeTrimStart: 0, takeTrimEnd: 0, takeUndoAvailable: false,
     melodyAnalysing: false, melodyAnalysed: false, melodyPlaying: false, melodyPlayingSource: "", melodyPlayingId: -1, melodyPosition: 0, melodyLength: 0, melodyKey: "", melodyNotes: [],
     looperRecording: false, looperPreRoll: false, looperPlaying: false, looperLooping: true, looperOverdub: false, loopPlaybackReverse: false, loopPlaybackHalfSpeed: false, captureStemsEnabled: false, stemsAvailable: false, stemSource: "", looperCountInBeats: 4, looperCropStartBeats: 0, looperCropEndBeats: 0, audioLoopStart: 0, audioLoopPosition: 0, audioLoopLength: 0, audioLoopPeaks: [], chainLevels: [], maxRecordSamples: 0, loopUndoAvailable: false, loopRedoAvailable: false, looperSourceName: "",
  };
  return {
    ...raw,
    inputLevel: Number(raw.inputLevel ?? 0),
    inputPeak: Number(raw.inputPeak ?? 0),
    recordLevel: Number(raw.recordLevel ?? 0),
    recordPeak: Number(raw.recordPeak ?? 0),
    outputLevel: Number(raw.outputLevel ?? 0),
    outputPeak: Number(raw.outputPeak ?? 0),
    loopPlayLevel: Number(raw.loopPlayLevel ?? 0),
    loopPlayPeak: Number(raw.loopPlayPeak ?? 0),
    inputClipped: Boolean(raw.inputClipped),
    recordClipped: Boolean(raw.recordClipped),
    outputClipped: Boolean(raw.outputClipped),
    loopClipped: Boolean(raw.loopClipped),
    recording: Boolean(raw.recording),
    recordingLength: Number(raw.recordingLength ?? 0),
    recordingSampleRate: Number(raw.recordingSampleRate ?? 0),
    playingSnippetId: Number(raw.playingSnippetId ?? -1),
    playingPosition: Number(raw.playingPosition ?? 0),
    metronomeEnabled: raw.metronomeEnabled !== false,
    bpm: Number(raw.bpm ?? 120),
    countInBeats: Number(raw.countInBeats ?? 4),
    timeSignatureNumerator: Number(raw.timeSignatureNumerator ?? 4),
    timeSignatureDenominator: Number(raw.timeSignatureDenominator ?? 4),
    tunerOpen: Boolean(raw.tunerOpen),
    tunerMonitorMute: Boolean(raw.tunerMonitorMute),
    tunerFrequency: Number(raw.tunerFrequency ?? 0),
    tunerConfidence: Number(raw.tunerConfidence ?? 0),
    tunerReferencePitch: Number(raw.tunerReferencePitch ?? 440),
    tunerNote: raw.tunerNote ?? "",
    tunerCents: Number(raw.tunerCents ?? 0),
    loopLevel: Number(raw.loopLevel ?? 0),
    overdubLevel: Number(raw.overdubLevel ?? 0),
    dryLevel: Number(raw.dryLevel ?? 0),
    clipGuardEnabled: Boolean(raw.clipGuardEnabled),
    clipGuardCeiling: Number(raw.clipGuardCeiling ?? -1),
    clickDuringCapture: raw.clickDuringCapture !== false,
    clickPitch: Number(raw.clickPitch ?? 1000),
    clickLevel: Number(raw.clickLevel ?? 0),
    clickAccentPitch: Number(raw.clickAccentPitch ?? 1500),
    clickDecay: Number(raw.clickDecay ?? 90),
    clickVolume: Number(raw.clickVolume ?? 0.35),
    clickAccentVolume: Number(raw.clickAccentVolume ?? 0.5),
    clickNoise: Number(raw.clickNoise ?? 0.1),
    clickSubdivision: Number(raw.clickSubdivision ?? 0),
    clickAccents: Array.isArray(raw.clickAccents) ? raw.clickAccents.map(Boolean) : [],
    midiClockEnabled: Boolean(raw.midiClockEnabled),
    midiClockOnRecord: Boolean(raw.midiClockOnRecord),
    midiOutputDevice: typeof raw.midiOutputDevice === "string" ? raw.midiOutputDevice : "",
    midiOutputDeviceList: Array.isArray(raw.midiOutputDeviceList) ? raw.midiOutputDeviceList : [],
    standalone: Boolean(raw.standalone),
    maximised: Boolean(raw.maximised),
     preRollActive: Boolean(raw.preRollActive),
     transportPosition: Number(raw.transportPosition ?? 0),
     practiceRunning: Boolean(raw.practiceRunning),
     practicePosition: Number(raw.practicePosition ?? 0),
     songPlaying: Boolean(raw.songPlaying),
     songPosition: Number(raw.songPosition ?? 0),
     songSectionIndex: Number(raw.songSectionIndex ?? -1),
     songLoopSection: Boolean(raw.songLoopSection),
     songCapture: raw.songCapture && typeof raw.songCapture === "object" ? raw.songCapture : null,
     takePending: Boolean(raw.takePending),
     takeLength: Number(raw.takeLength ?? 0),
     takeTrimStart: Number(raw.takeTrimStart ?? 0),
     takeTrimEnd: Number(raw.takeTrimEnd ?? raw.takeLength ?? 0),
     takeUndoAvailable: Boolean(raw.takeUndoAvailable),
     takePlaying: Boolean(raw.takePlaying),
     takePosition: Number(raw.takePosition ?? 0),
     takePeaks: Array.isArray(raw.takePeaks) ? raw.takePeaks : [],
     takes: Array.isArray(raw.takes) ? raw.takes : [],
     selectedTakeId: Number(raw.selectedTakeId ?? -1),
     looperRecording: Boolean(raw.looperRecording), looperPreRoll: Boolean(raw.looperPreRoll), looperPlaying: Boolean(raw.looperPlaying), looperLooping: raw.looperLooping !== false, looperOverdub: Boolean(raw.looperOverdub), loopPlaybackReverse: Boolean(raw.loopPlaybackReverse), loopPlaybackHalfSpeed: Boolean(raw.loopPlaybackHalfSpeed), captureStemsEnabled: Boolean(raw.captureStemsEnabled), stemsAvailable: Boolean(raw.stemsAvailable), stemSource: raw.stemSource ?? "", looperCountInBeats: Number(raw.looperCountInBeats ?? 4), looperLengthBars: Number(raw.looperLengthBars ?? 0), looperCropStartBeats: Number(raw.looperCropStartBeats ?? 0), looperCropEndBeats: Number(raw.looperCropEndBeats ?? 0), audioLoopStart: Number(raw.audioLoopStart ?? 0), audioLoopPosition: Number(raw.audioLoopPosition ?? 0), audioLoopLength: Number(raw.audioLoopLength ?? 0), audioLoopPeaks: Array.isArray(raw.audioLoopPeaks) ? raw.audioLoopPeaks : [], chainLevels: Array.isArray(raw.chainLevels) ? raw.chainLevels : [], maxRecordSamples: Number(raw.maxRecordSamples ?? 0), loopUndoAvailable: Boolean(raw.loopUndoAvailable), loopRedoAvailable: Boolean(raw.loopRedoAvailable), looperSourceName: typeof raw.looperSourceName === "string" ? raw.looperSourceName : "",
  };
}

export default function App() {
  const initial = useMemo(readInitialParameters, []);
  const [input, setInput] = useState(initial.input);
  const [output, setOutput] = useState(initial.output);
  const [snippets, setSnippets] = useState(readInitialSnippets);
  const [tagNames, setTagNames] = useState(readInitialTagNames);
  const [setlists, setSetlists] = useState(readInitialSetlists);
  const [songs, setSongs] = useState(readInitialSongs);
  const [activeSongId, setActiveSongId] = useState(readInitialActiveSongId);
  const [transport, setTransport] = useState(readInitialTransport);
  const [notification, setNotification] = useState(null);
  const [dragActive, setDragActive] = useState(false);
  const [vst3, setVst3] = useState(() => {
    const initialPresets = getInitialData().chainPresets;
    return {
      chains: [],
      openEditors: [],
      chainPresets: Array.isArray(initialPresets) ? initialPresets : [],
      available: [],
      defaultFolder: "",
      inputChannels: 2,
      midiInputDevices: [],
      restoring: false,
      restoreError: "",
      quarantine: [],
    };
  });
  const [scanState, setScanState] = useState({ active: false, current: 0, total: 0, currentFile: "", folder: "" });
  const [theme, setTheme] = useState(() => {
    try {
      return localStorage.getItem("bp:theme") === "dark" ? "dark" : "light";
    } catch {
      return "light";
    }
  });
  useEffect(() => {
    document.documentElement.dataset.theme = theme;
    try {
      localStorage.setItem("bp:theme", theme);
    } catch {
      /* ignore storage failures */
    }
  }, [theme]);
  const toggleTheme = () => setTheme((prev) => (prev === "dark" ? "light" : "dark"));

  const [recordingMode, setRecordingMode] = useState(readInitialRecordingMode);
  // "studio" | "jam" | "stage"
  const [workspaceMode, setWorkspaceMode] = useState("studio");
  const { scale = 1 } = useUiScale() ?? {};
  const [fxCollapsed, setFxCollapsed] = useState(readInitialFxCollapsed);
  const [libraryWidth, setLibraryWidth] = useState(() => {
    try {
      const v = Number(localStorage.getItem("bp:libraryWidth"));
      return Number.isFinite(v) && v >= 190 && v <= 560 ? v : 340;
    } catch {
      return 340;
    }
  });
  const [fxHeight, setFxHeight] = useState(() => {
    try {
      const raw = localStorage.getItem("bp:fxHeight");
      if (raw === null || raw === "auto") return null;
      const v = Number(raw);
      return Number.isFinite(v) && v >= 88 && v <= 540 ? v : null;
    } catch {
      return null;
    }
  });
  const [draggingSplit, setDraggingSplit] = useState(null);

  const persistSplit = (key, value) => {
    try {
      localStorage.setItem(key, String(Math.round(value)));
    } catch {
      /* ignore storage failures */
    }
  };

  const beginLibraryResize = (event) => {
    if (event.button !== 0) return;
    event.preventDefault();
    const target = event.currentTarget;
    const workspaceEl = target.closest(".daw-workspace");
    const startX = event.clientX;
    const startWidth = libraryWidth;
    const currentScale = scale || 1;
    const workspaceWidth = workspaceEl
      ? workspaceEl.getBoundingClientRect().width / currentScale
      : 1200;
    const maxWidth = Math.max(220, Math.min(560, Math.round(workspaceWidth - 380)));

    let latestWidth = startWidth;
    let rafId = 0;

    setDraggingSplit("library");
    document.body.style.cursor = "col-resize";
    target.setPointerCapture?.(event.pointerId);

    const applyLive = () => {
      rafId = 0;
      if (workspaceEl) {
        workspaceEl.style.setProperty("--daw-library-width", `${latestWidth}px`);
      }
    };

    const onMove = (moveEvent) => {
      const dx = (startX - moveEvent.clientX) / currentScale;
      const next = Math.max(200, Math.min(maxWidth, Math.round(startWidth + dx)));
      if (next === latestWidth) return;
      latestWidth = next;
      if (!rafId) rafId = window.requestAnimationFrame(applyLive);
    };

    const finish = (endEvent) => {
      if (rafId) {
        window.cancelAnimationFrame(rafId);
        rafId = 0;
      }
      if (endEvent && typeof endEvent.clientX === "number") {
        const dx = (startX - endEvent.clientX) / currentScale;
        latestWidth = Math.max(200, Math.min(maxWidth, Math.round(startWidth + dx)));
      }
      if (workspaceEl) {
        workspaceEl.style.setProperty("--daw-library-width", `${latestWidth}px`);
      }
      setLibraryWidth(latestWidth);
      persistSplit("bp:libraryWidth", latestWidth);
      setDraggingSplit(null);
      document.body.style.cursor = "";
      if (endEvent?.pointerId != null && target.hasPointerCapture?.(endEvent.pointerId)) {
        target.releasePointerCapture(endEvent.pointerId);
      }
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", finish);
      window.removeEventListener("pointercancel", finish);
      target.removeEventListener("lostpointercapture", finish);
    };

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", finish);
    window.addEventListener("pointercancel", finish);
    target.addEventListener("lostpointercapture", finish);
  };

  const beginFxResize = (event) => {
    if (event.button !== 0) return;
    event.preventDefault();
    const target = event.currentTarget;
    const mainEl = target.closest(".daw-main");
    const dockEl = target.nextElementSibling;
    const currentScale = scale || 1;
    const startY = event.clientY;
    const measured = dockEl ? Math.round(dockEl.getBoundingClientRect().height / currentScale) : 260;
    const startHeight = fxHeight ?? measured;
    const mainHeight = mainEl
      ? mainEl.getBoundingClientRect().height / currentScale
      : 720;
    const maxHeight = Math.max(140, Math.min(540, Math.round(mainHeight - 160)));

    let latestHeight = startHeight;
    let rafId = 0;

    setDraggingSplit("fx");
    document.body.style.cursor = "row-resize";
    target.setPointerCapture?.(event.pointerId);

    // Ensure custom-height mode is active immediately when dragging from auto-fit.
    if (fxHeight == null) setFxHeight(startHeight);

    const applyLive = () => {
      rafId = 0;
      if (dockEl) {
        dockEl.style.height = `${latestHeight}px`;
      }
    };

    const onMove = (moveEvent) => {
      const dy = (startY - moveEvent.clientY) / currentScale;
      const next = Math.max(88, Math.min(maxHeight, Math.round(startHeight + dy)));
      if (next === latestHeight) return;
      latestHeight = next;
      if (!rafId) rafId = window.requestAnimationFrame(applyLive);
    };

    const finish = (endEvent) => {
      if (rafId) {
        window.cancelAnimationFrame(rafId);
        rafId = 0;
      }
      if (endEvent && typeof endEvent.clientY === "number") {
        const dy = (startY - endEvent.clientY) / currentScale;
        latestHeight = Math.max(88, Math.min(maxHeight, Math.round(startHeight + dy)));
      }
      if (dockEl) {
        dockEl.style.height = `${latestHeight}px`;
      }
      setFxHeight(latestHeight);
      persistSplit("bp:fxHeight", latestHeight);
      setDraggingSplit(null);
      document.body.style.cursor = "";
      if (endEvent?.pointerId != null && target.hasPointerCapture?.(endEvent.pointerId)) {
        target.releasePointerCapture(endEvent.pointerId);
      }
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", finish);
      window.removeEventListener("pointercancel", finish);
      target.removeEventListener("lostpointercapture", finish);
    };

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", finish);
    window.addEventListener("pointercancel", finish);
    target.addEventListener("lostpointercapture", finish);
  };
  const [practice, setPractice] = useState(readInitialPractice);
  // Session-only chord scratchpad (0058). Nothing is written to localStorage
  // or host state; the idea survives while the app is open.
  const [chords, setChords] = useState(() => ({
    root: practice.root,
    scale: practice.scale,
    sevenths: false,
    selectedPcs: [],
    view: "chords",
    previewScale: null,
    chordSet: [],
  }));

  // Which header tool popover owns the live pitch analysis. The backend's
  // persisted `tunerOpen` flag is a single shared "analysis running" bit;
  // keeping one frontend owner (seeded from it on init and reconciled below
  // when a late host-state restore changes it) stops the Tuner and Scales
  // popovers from both claiming it. Chords is a non-analysis tool in the
  // same owner slot, so it still closes the others without starting the
  // worker. Only ever one of "tuner" / "scales" / "chords" / null.
  const [activeTool, setActiveTool] = useState(() => (transport.tunerOpen ? "tuner" : null));
  const { overlayNode } = useUiScale() ?? {};

  // Follow the authoritative backend analysis flag. A late host-state restore
  // can flip `tunerOpen` after the editor mounted: adopt an open analysis
  // (keep Tuner/Scales, else default to the Tuner so the running worker has a
  // visible owner; a Chords popover yields to it) and drop a closed one while
  // preserving Chords. The pure step returns the previous owner unchanged when
  // nothing moves, so this never re-emits and never loops on the 30 Hz
  // transport pushes; it emits no event and leaves `tunerMonitorMute` alone.
  useEffect(() => {
    setActiveTool((prev) => reconcileActiveTool(prev, transport.tunerOpen));
  }, [transport.tunerOpen]);

  const handlePersistPractice = (root, scale) => {
    setPractice({ root, scale });
    persistPractice(root, scale);
  };

  const handleChordsChange = (patch) => {
    setChords((prev) => ({ ...prev, ...patch }));
  };

  const handleRecordingModeChange = (mode) => {
    setRecordingMode(mode);
    try {
      localStorage.setItem(RECORDING_MODE_KEY, mode);
    } catch {
      // Persisting the tab choice is best-effort; a blocked storage
      // (private mode, quota) must not break the switch.
    }
  };

  const handleToggleFxCollapsed = () => {
    setFxCollapsed((prev) => {
      const next = !prev;
      try { localStorage.setItem(FX_COLLAPSED_KEY, String(next)); } catch { /* best-effort */ }
      return next;
    });
  };

  const handleDismissNotification = useCallback(() => setNotification(null), []);

  // Load a library snippet into the looper (0056): switch to the Loop tab so
  // the result is visible, then ask the backend to seed the loop.
  const handleLoadIntoLooper = (id) => {
    handleRecordingModeChange("loop");
    emit(FRONTEND_EVENTS.loadSnippetIntoLooper, { id });
  };

  // WAI-ARIA tabs pattern: Left/Right arrows cycle the tab and move
  // focus with it; only the active tab is in the tab order.
  const handleRecordingTabsKeyDown = (e) => {
    if (e.key !== "ArrowLeft" && e.key !== "ArrowRight") return;
    e.preventDefault();
    const index = RECORDING_MODES.indexOf(recordingMode);
    const step = e.key === "ArrowRight" ? 1 : -1;
    const next = RECORDING_MODES[(index + step + RECORDING_MODES.length) % RECORDING_MODES.length];
    handleRecordingModeChange(next);
    document.getElementById(`recording-tab-${next}`)?.focus();
  };

  // Global transport shortcuts (0020). Space starts/stops capture for the
  // active recording tab, Enter saves a pending take, Esc stops playback.
  // Ignored while typing or when focus is on a control, so Space/Enter still
  // activate the focused button/select instead of double-firing.
  useEffect(() => {
    const isEditable = (el) => {
      if (!el) return false;
      const tag = el.tagName;
      return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || el.isContentEditable;
    };
    const isControl = (el) => Boolean(el && el.closest
      && el.closest("button, a, [role='button'], [role='tab'], [role='switch'], [role='slider']"));

    const onKeyDown = (e) => {
      if (e.defaultPrevented || workspaceMode !== "studio") return;

      const editable = isEditable(e.target) || isEditable(document.activeElement);

      const capturing = transport.recording || transport.preRollActive
        || transport.looperRecording || transport.looperPreRoll;

      // Keep native text undo; take overdubs have undo only, loops also redo.
      if (!editable && (e.ctrlKey || e.metaKey) && !e.altKey
          && (e.key === "z" || e.key === "Z" || e.key === "y" || e.key === "Y")) {
        const redo = e.shiftKey || e.key === "y" || e.key === "Y";
        if (recordingMode === "loop") {
          e.preventDefault();
          emit(redo ? FRONTEND_EVENTS.loopRedo : FRONTEND_EVENTS.loopUndo);
        } else if (!redo) {
          e.preventDefault();
          if (transport.takeUndoAvailable && !capturing && !transport.takePlaying
              && !transport.melodyPlaying && !transport.looperPlaying
              && Number(transport.playingSnippetId ?? -1) < 0) emit(FRONTEND_EVENTS.takeUndo);
        }
        return;
      }

      if (e.metaKey || e.ctrlKey || e.altKey) return;
      if (editable) return;

      if (e.key === " ") {
        if (isControl(document.activeElement)) return;
        // The Song tab owns Space: the selected section is local to <Song>,
        // so this handler must neither preventDefault nor record here.
        if (recordingMode === "song") return;
        e.preventDefault();
        if (recordingMode === "take") {
          const capturing = transport.recording || transport.preRollActive;
          if (capturing) emit(FRONTEND_EVENTS.stopRecording);
          else emit(FRONTEND_EVENTS.startRecording);
        } else {
          const capturing = transport.looperRecording || transport.looperPreRoll;
          emit(FRONTEND_EVENTS.setLooperRecording, { enabled: !capturing });
        }
        return;
      }

      if (e.key === "Enter") {
        if (isControl(document.activeElement)) return;
        if (recordingMode === "take" && transport.takePending && !capturing && !transport.takePlaying) {
          e.preventDefault();
          emit(FRONTEND_EVENTS.saveTake, { id: transport.selectedTakeId });
        }
        return;
      }

      // Delete the selected take without confirmation (deliberate, 0037).
      if (e.key === "Delete" || e.key === "Backspace") {
        if (isControl(document.activeElement)) return;
        if (recordingMode === "take" && transport.takePending
            && transport.selectedTakeId >= 0 && !capturing && !transport.takePlaying) {
          e.preventDefault();
          emit(FRONTEND_EVENTS.discardTake, { id: transport.selectedTakeId });
        }
        return;
      }

      // Tap tempo (0049): the backend ignores taps during a capture.
      if (e.key === "t" || e.key === "T") {
        e.preventDefault();
        emit(FRONTEND_EVENTS.tapTempo, { t: performance.now() });
        return;
      }

      if (e.key === "Escape") {
        // The Song tab owns Escape while it is on screen: it closes a picker
        // first, then stops its capture/playback/rehearsal, and only then
        // falls back to shared playback. Handling practice here as well would
        // emit the stop twice.
        if (recordingMode === "song") return;
        if (Number(transport.playingSnippetId ?? -1) >= 0) emit(FRONTEND_EVENTS.stopPlayback);
        if (transport.takePlaying && !capturing) emit(FRONTEND_EVENTS.setTakePlayback, { enabled: false });
        if (transport.practiceRunning) emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: false });
      }
    };

    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [
    workspaceMode,
    recordingMode,
    transport.recording,
    transport.preRollActive,
    transport.looperRecording,
    transport.looperPreRoll,
    transport.looperPlaying,
    transport.takePending,
    transport.takePlaying,
    transport.takeUndoAvailable,
    transport.melodyPlaying,
    transport.selectedTakeId,
    transport.playingSnippetId,
    transport.practiceRunning,
  ]);

  // Splash lifecycle. `showing` -> `leaving` (fade) -> `hidden`. The splash
  // stays up until the first chain snapshot arrives (covering the WebView2
  // boot + first round trip) and then until any deferred plugin restore
  // finishes — the backend loads saved VST3s one at a time on startup.
  const forceSplashPreview = import.meta.env.DEV && typeof window !== "undefined" && new URLSearchParams(window.location.search).has("splash");
  const isBrowserDevPreview = import.meta.env.DEV && typeof window !== "undefined" && !window.__JUCE__ && !forceSplashPreview;
  const [splashPhase, setSplashPhase] = useState(isBrowserDevPreview ? "hidden" : "showing");
  const [chainSnapshotReceived, setChainSnapshotReceived] = useState(isBrowserDevPreview);
  const mountedAt = useRef(Date.now());

  useEffect(() => {
    if (!chainSnapshotReceived || splashPhase !== "showing") return;
    if (vst3.restoring) return;
    const elapsed = Date.now() - mountedAt.current;
    const delay = Math.max(0, SPLASH_MIN_MS - elapsed);
    const t = setTimeout(() => setSplashPhase("leaving"), delay);
    return () => clearTimeout(t);
  }, [chainSnapshotReceived, splashPhase, vst3.restoring]);

  useEffect(() => {
    if (splashPhase !== "leaving") return;
    const t = setTimeout(() => setSplashPhase("hidden"), SPLASH_FADE_MS);
    return () => clearTimeout(t);
  }, [splashPhase]);

  useEffect(() => {
    const unsubParam = subscribe(BACKEND_EVENTS.parameters, (payload) => {
      if (typeof payload !== "object" || payload == null) return;
      if (payload.input !== undefined) setInput(Number(payload.input));
      if (payload.output !== undefined) setOutput(Number(payload.output));
    });
    return unsubParam;
  }, []);

  useEffect(() => {
    const unsubSnippets = subscribe(BACKEND_EVENTS.snippets, (payload) => {
      if (Array.isArray(payload)) {
        setSnippets(payload);
        return;
      }
      if (typeof payload === "object" && payload !== null) {
        if (Array.isArray(payload.snippets)) setSnippets(payload.snippets);
        if (payload.tagNames && typeof payload.tagNames === "object") setTagNames(payload.tagNames);
        if (Array.isArray(payload.setlists)) setSetlists(payload.setlists);
        if (Array.isArray(payload.songs)) setSongs(payload.songs.map(normaliseSong).filter(Boolean));
        setTransport((prev) => ({
          ...prev,
          libraryFolder: payload.libraryFolder ?? prev.libraryFolder,
          lastSaveError: payload.lastSaveError ?? "",
        }));
      }
    });
    return unsubSnippets;
  }, []);

  // Ask the backend for a fresh snippet snapshot once the page is
  // ready. The processor's restoreUserState() loads snippets from
  // disk in its constructor — before the editor is constructed —
  // so the libraryChanged notification has no listener attached
  // and is lost. The withInitialisationData blob can also race the
  // page mount, so we don't rely on it. This explicit request is
  // the same pattern the chain UI uses for frontendGetVst3Chain.
  useEffect(() => {
    emit(FRONTEND_EVENTS.getSnippets);
  }, []);

  // Same pattern for the chain snapshot — the splash needs it to know
  // whether a deferred plugin restore is in flight. The emit from
  // PluginChain coalesces with this one into a single snapshot.
  useEffect(() => {
    emit(FRONTEND_EVENTS.getVst3Chain);
  }, []);

  useEffect(() => {
    const unsubTransport = subscribe(BACKEND_EVENTS.transport, (payload) => {
      if (typeof payload !== "object" || payload == null) return;
      setTransport((prev) => ({
        ...prev,
        recording: Boolean(payload.recording),
        recordingLength: Number(payload.recordingLength ?? 0),
        recordingSampleRate: Number(payload.recordingSampleRate ?? prev.recordingSampleRate),
        playingSnippetId: Number(payload.playingSnippetId ?? -1),
        playingPosition: Number(payload.playingPosition ?? 0),
        inputLevel: Number(payload.inputLevel ?? 0),
        inputPeak: Number(payload.inputPeak ?? 0),
        recordLevel: Number(payload.recordLevel ?? prev.recordLevel ?? 0),
        recordPeak: Number(payload.recordPeak ?? prev.recordPeak ?? 0),
        outputLevel: Number(payload.outputLevel ?? prev.outputLevel ?? 0),
        outputPeak: Number(payload.outputPeak ?? prev.outputPeak ?? 0),
        loopPlayLevel: Number(payload.loopPlayLevel ?? prev.loopPlayLevel ?? 0),
        loopPlayPeak: Number(payload.loopPlayPeak ?? prev.loopPlayPeak ?? 0),
        inputClipped: payload.inputClipped !== undefined ? Boolean(payload.inputClipped) : prev.inputClipped,
        recordClipped: payload.recordClipped !== undefined ? Boolean(payload.recordClipped) : prev.recordClipped,
        outputClipped: payload.outputClipped !== undefined ? Boolean(payload.outputClipped) : prev.outputClipped,
        loopClipped: payload.loopClipped !== undefined ? Boolean(payload.loopClipped) : prev.loopClipped,
        libraryFolder: payload.libraryFolder ?? prev.libraryFolder,
        lastSaveError: payload.lastSaveError ?? prev.lastSaveError,
        metronomeEnabled: payload.metronomeEnabled !== undefined ? Boolean(payload.metronomeEnabled) : prev.metronomeEnabled,
        bpm:              payload.bpm !== undefined              ? Number(payload.bpm)              : prev.bpm,
        countInBeats:     payload.countInBeats !== undefined     ? Number(payload.countInBeats)     : prev.countInBeats,
        timeSignatureNumerator:   payload.timeSignatureNumerator   !== undefined ? Number(payload.timeSignatureNumerator)   : prev.timeSignatureNumerator,
        timeSignatureDenominator: payload.timeSignatureDenominator !== undefined ? Number(payload.timeSignatureDenominator) : prev.timeSignatureDenominator,
        tunerOpen:          payload.tunerOpen          !== undefined ? Boolean(payload.tunerOpen)          : prev.tunerOpen,
        tunerMonitorMute:   payload.tunerMonitorMute   !== undefined ? Boolean(payload.tunerMonitorMute)   : prev.tunerMonitorMute,
        tunerFrequency:     payload.tunerFrequency     !== undefined ? Number(payload.tunerFrequency)     : prev.tunerFrequency,
        tunerConfidence:    payload.tunerConfidence    !== undefined ? Number(payload.tunerConfidence)    : prev.tunerConfidence,
        tunerReferencePitch: payload.tunerReferencePitch !== undefined ? Number(payload.tunerReferencePitch) : prev.tunerReferencePitch,
        tunerNote:          payload.tunerNote          !== undefined ? String(payload.tunerNote)          : prev.tunerNote,
        tunerCents:         payload.tunerCents         !== undefined ? Number(payload.tunerCents)         : prev.tunerCents,
        loopLevel:        payload.loopLevel !== undefined        ? Number(payload.loopLevel)        : prev.loopLevel,
        dryLevel:         payload.dryLevel !== undefined         ? Number(payload.dryLevel)         : prev.dryLevel,
        overdubLevel:     payload.overdubLevel !== undefined     ? Number(payload.overdubLevel)     : prev.overdubLevel,
        clipGuardEnabled: payload.clipGuardEnabled !== undefined ? Boolean(payload.clipGuardEnabled) : prev.clipGuardEnabled,
        clipGuardCeiling: payload.clipGuardCeiling !== undefined ? Number(payload.clipGuardCeiling) : prev.clipGuardCeiling,
        clickDuringCapture: payload.clickDuringCapture !== undefined ? Boolean(payload.clickDuringCapture) : prev.clickDuringCapture,
        clickPitch:        payload.clickPitch        !== undefined ? Number(payload.clickPitch)        : prev.clickPitch,
        clickLevel:        payload.clickLevel        !== undefined ? Number(payload.clickLevel)        : prev.clickLevel,
        clickAccentPitch:  payload.clickAccentPitch  !== undefined ? Number(payload.clickAccentPitch)  : prev.clickAccentPitch,
        clickDecay:        payload.clickDecay        !== undefined ? Number(payload.clickDecay)        : prev.clickDecay,
        clickVolume:       payload.clickVolume       !== undefined ? Number(payload.clickVolume)       : prev.clickVolume,
        clickAccentVolume: payload.clickAccentVolume !== undefined ? Number(payload.clickAccentVolume) : prev.clickAccentVolume,
        clickNoise:        payload.clickNoise        !== undefined ? Number(payload.clickNoise)        : prev.clickNoise,
        clickSubdivision:  payload.clickSubdivision  !== undefined ? Number(payload.clickSubdivision)  : prev.clickSubdivision,
        clickAccents:      Array.isArray(payload.clickAccents) ? payload.clickAccents.map(Boolean) : prev.clickAccents,
        midiClockEnabled: payload.midiClockEnabled !== undefined ? Boolean(payload.midiClockEnabled) : prev.midiClockEnabled,
        midiClockOnRecord: payload.midiClockOnRecord !== undefined ? Boolean(payload.midiClockOnRecord) : prev.midiClockOnRecord,
        midiOutputDevice: typeof payload.midiOutputDevice === "string" ? payload.midiOutputDevice : prev.midiOutputDevice,
        midiOutputDeviceList: Array.isArray(payload.midiOutputDeviceList) ? payload.midiOutputDeviceList : prev.midiOutputDeviceList,
        standalone: payload.standalone !== undefined ? Boolean(payload.standalone) : prev.standalone,
        maximised: payload.maximised !== undefined ? Boolean(payload.maximised) : prev.maximised,
        preRollActive:    Boolean(payload.preRollActive),
         transportPosition: Number(payload.transportPosition ?? 0),
         practiceRunning: payload.practiceRunning !== undefined ? Boolean(payload.practiceRunning) : prev.practiceRunning,
         practicePosition: payload.practicePosition !== undefined ? Number(payload.practicePosition) : prev.practicePosition,
        songPlaying: payload.songPlaying !== undefined ? Boolean(payload.songPlaying) : prev.songPlaying,
        songPosition: payload.songPosition !== undefined ? Number(payload.songPosition) : prev.songPosition,
        songSectionIndex: payload.songSectionIndex !== undefined ? Number(payload.songSectionIndex) : prev.songSectionIndex,
        songLoopSection: payload.songLoopSection !== undefined ? Boolean(payload.songLoopSection) : prev.songLoopSection,
        songCapture: payload.songCapture !== undefined ? payload.songCapture : prev.songCapture,
         takePending: payload.takePending !== undefined ? Boolean(payload.takePending) : prev.takePending,
         takeLength: payload.takeLength !== undefined ? Number(payload.takeLength) : prev.takeLength,
         takeTrimStart: payload.takeTrimStart !== undefined ? Number(payload.takeTrimStart) : prev.takeTrimStart,
         takeTrimEnd: payload.takeTrimEnd !== undefined ? Number(payload.takeTrimEnd) : prev.takeTrimEnd,
         takeUndoAvailable: payload.takeUndoAvailable !== undefined ? Boolean(payload.takeUndoAvailable) : prev.takeUndoAvailable,
         takePlaying: payload.takePlaying !== undefined ? Boolean(payload.takePlaying) : prev.takePlaying,
         takePosition: Number(payload.takePosition ?? prev.takePosition ?? 0),
         takePeaks: Array.isArray(payload.takePeaks) ? payload.takePeaks : (prev.takePeaks ?? []),
         takes: Array.isArray(payload.takes) ? payload.takes : (prev.takes ?? []),
         selectedTakeId: payload.selectedTakeId !== undefined ? Number(payload.selectedTakeId) : prev.selectedTakeId,
         melodyAnalysing: payload.melodyAnalysing !== undefined ? Boolean(payload.melodyAnalysing) : prev.melodyAnalysing,
         melodyAnalysed: payload.melodyAnalysed !== undefined ? Boolean(payload.melodyAnalysed) : prev.melodyAnalysed,
         melodyPlaying: payload.melodyPlaying !== undefined ? Boolean(payload.melodyPlaying) : prev.melodyPlaying,
         melodyPlayingSource: typeof payload.melodyPlayingSource === "string" ? payload.melodyPlayingSource : (prev.melodyPlayingSource ?? ""),
         melodyPlayingId: payload.melodyPlayingId !== undefined ? Number(payload.melodyPlayingId) : (prev.melodyPlayingId ?? -1),
         melodyPosition: Number(payload.melodyPosition ?? prev.melodyPosition ?? 0),
         melodyLength: Number(payload.melodyLength ?? prev.melodyLength ?? 0),
         melodyKey: typeof payload.melodyKey === "string" ? payload.melodyKey : (prev.melodyKey ?? ""),
         melodyNotes: Array.isArray(payload.melodyNotes) ? payload.melodyNotes : (prev.melodyNotes ?? []),
         looperRecording: payload.looperRecording !== undefined ? Boolean(payload.looperRecording) : prev.looperRecording,
         looperPreRoll: payload.looperPreRoll !== undefined ? Boolean(payload.looperPreRoll) : prev.looperPreRoll,
         looperPlaying: payload.looperPlaying !== undefined ? Boolean(payload.looperPlaying) : prev.looperPlaying,
         looperLooping: payload.looperLooping !== undefined ? Boolean(payload.looperLooping) : prev.looperLooping,
         looperOverdub: payload.looperOverdub !== undefined ? Boolean(payload.looperOverdub) : prev.looperOverdub,
         loopPlaybackReverse: payload.loopPlaybackReverse !== undefined ? Boolean(payload.loopPlaybackReverse) : prev.loopPlaybackReverse,
         loopPlaybackHalfSpeed: payload.loopPlaybackHalfSpeed !== undefined ? Boolean(payload.loopPlaybackHalfSpeed) : prev.loopPlaybackHalfSpeed,
         captureStemsEnabled: payload.captureStemsEnabled !== undefined ? Boolean(payload.captureStemsEnabled) : prev.captureStemsEnabled,
         stemsAvailable: payload.stemsAvailable !== undefined ? Boolean(payload.stemsAvailable) : prev.stemsAvailable,
         stemSource: payload.stemSource !== undefined ? String(payload.stemSource) : prev.stemSource,
         saveDryEnabled: payload.saveDryEnabled !== undefined ? Boolean(payload.saveDryEnabled) : prev.saveDryEnabled,
         takeHasDry: payload.takeHasDry !== undefined ? Boolean(payload.takeHasDry) : prev.takeHasDry,
         takeReviewDry: payload.takeReviewDry !== undefined ? Boolean(payload.takeReviewDry) : prev.takeReviewDry,
         loopHasDry: payload.loopHasDry !== undefined ? Boolean(payload.loopHasDry) : prev.loopHasDry,
         playingSnippetDry: payload.playingSnippetDry !== undefined ? Boolean(payload.playingSnippetDry) : prev.playingSnippetDry,
         loopUndoAvailable: payload.loopUndoAvailable !== undefined ? Boolean(payload.loopUndoAvailable) : prev.loopUndoAvailable,
         loopRedoAvailable: payload.loopRedoAvailable !== undefined ? Boolean(payload.loopRedoAvailable) : prev.loopRedoAvailable,
         maxRecordSamples: payload.maxRecordSamples !== undefined ? Number(payload.maxRecordSamples) : prev.maxRecordSamples,
         looperCountInBeats: payload.looperCountInBeats !== undefined ? Number(payload.looperCountInBeats) : prev.looperCountInBeats,
         looperLengthBars: payload.looperLengthBars !== undefined ? Number(payload.looperLengthBars) : prev.looperLengthBars,
         looperCropStartBeats: payload.looperCropStartBeats !== undefined ? Number(payload.looperCropStartBeats) : prev.looperCropStartBeats,
         looperCropEndBeats: payload.looperCropEndBeats !== undefined ? Number(payload.looperCropEndBeats) : prev.looperCropEndBeats,
         audioLoopStart: Number(payload.audioLoopStart ?? prev.audioLoopStart ?? 0),
         audioLoopPosition: Number(payload.audioLoopPosition ?? prev.audioLoopPosition ?? 0),
         audioLoopLength: Number(payload.audioLoopLength ?? prev.audioLoopLength ?? 0),
         audioLoopPeaks: Array.isArray(payload.audioLoopPeaks) ? payload.audioLoopPeaks : (prev.audioLoopPeaks ?? []),
         looperSourceName: typeof payload.looperSourceName === "string" ? payload.looperSourceName : (prev.looperSourceName ?? ""),
         chainLevels: Array.isArray(payload.chainLevels) ? payload.chainLevels : (prev.chainLevels ?? []),
      }));
    });
    return unsubTransport;
  }, []);

  // Song rehearsal safety net (0066): the Song tab's own stop-at-end effect
  // only runs while that tab is mounted, and the run survives a tab switch.
  // Stop the click from anywhere once it passes the song's end. A later-section
  // start has the same absolute end: startBar*bar + lead + (totalBars-startBar)*bar
  // = lead + totalBars*bar. The backend's disable is idempotent, so a duplicate
  // with the Song's local stop is harmless.
  const practiceEndStopRef = useRef(false);
  useEffect(() => {
    if (!transport.practiceRunning) {
      practiceEndStopRef.current = false;
      return;
    }
    const song = songs.find((entry) => entry.id === activeSongId) ?? songs[0] ?? null;
    if (!song) {
      practiceEndStopRef.current = false;
      return;
    }
    const bar = barSamples(song.bpm, song, Number(transport.recordingSampleRate ?? 0));
    if (!(bar > 0)) {
      practiceEndStopRef.current = false;
      return;
    }
    const lead = Number(transport.countInBeats ?? 0) > 0 ? bar : 0;
    const end = lead + totalBars(song) * bar;
    if (!(end > 0) || Number(transport.practicePosition ?? 0) < end) {
      practiceEndStopRef.current = false;
      return;
    }
    if (practiceEndStopRef.current) return;
    practiceEndStopRef.current = true;
    emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: false });
  }, [transport.practiceRunning, transport.practicePosition, transport.countInBeats,
      transport.recordingSampleRate, songs, activeSongId]);

  useEffect(() => {
    const unsubNotify = subscribe(BACKEND_EVENTS.notify, (payload) => {
      if (typeof payload !== "object" || payload == null) return;
      setNotification({ message: String(payload.message ?? ""), level: String(payload.level ?? "info") });
    });
    return unsubNotify;
  }, []);

  useEffect(() => {
    const unsubChain = subscribe(BACKEND_EVENTS.vst3Chain, (payload) => {
      if (typeof payload !== "object" || payload == null) return;

      const normalizeChain = (raw, fallback) => {
        const base = raw && typeof raw === "object" ? raw : {};
        const inputs = Array.isArray(base.inputs) ? base.inputs : (fallback?.inputs ?? [0, 1]);
        const midiChannels = Array.isArray(base.midiChannels)
          ? base.midiChannels
          : (fallback?.midiChannels ?? Array.from({ length: 16 }, (_, i) => i + 1));
        return {
          id: String(base.id ?? fallback?.id ?? ""),
          name: String(base.name ?? fallback?.name ?? ""),
          inputs,
          wantsMidi: base.wantsMidi !== undefined ? Boolean(base.wantsMidi) : (fallback?.wantsMidi ?? true),
          recordOnCapture: base.recordOnCapture !== undefined ? Boolean(base.recordOnCapture) : true,
          volume: Number(base.volume ?? 0),
          muted: Boolean(base.muted),
          monitorSolo: Boolean(base.monitorSolo),
          monitorMuted: Boolean(base.monitorMuted),
          midiChannels,
          midiInputDevice: typeof base.midiInputDevice === "string" ? base.midiInputDevice : (fallback?.midiInputDevice ?? ""),
          pending: Number(base.pending ?? 0),
          slots: Array.isArray(base.slots) ? base.slots : [],
        };
      };

      const openEditors = Array.isArray(payload.openEditors) ? payload.openEditors : [];
      const available = Array.isArray(payload.plugins) ? payload.plugins : [];
      const defaultFolder = typeof payload.folder === "string" ? payload.folder : "";
      const inputChannels = Number.isFinite(payload.inputChannels) ? Number(payload.inputChannels) : 2;

      setChainSnapshotReceived(true);
      setVst3((prev) => {
        const chainPresets = Array.isArray(payload.chainPresets) ? payload.chainPresets : prev.chainPresets;
        let chains = prev.chains;
        if (Array.isArray(payload.chains)) {
          chains = payload.chains.map((c) => normalizeChain(c, null));
        } else if (!Array.isArray(prev.chains) || prev.chains.length === 0) {
          // Legacy midiChain/audioChain-keyed payloads (old builds) are
          // migrated once; partial snapshots (e.g. scan progress) that
          // omit the chains array keep whatever chains we already have.
          const midi = payload.midiChain ?? null;
          const audio = payload.audioChain ?? payload.chain ?? null;
          chains = [
            normalizeChain(midi, { id: "chain0", name: "MIDI Chain", wantsMidi: true }),
            normalizeChain(audio, { id: "chain1", name: "Audio FX Chain", wantsMidi: false }),
          ];
        }
        return {
          chains,
          openEditors,
          chainPresets,
          available,
          defaultFolder,
          inputChannels,
          midiInputDevices: Array.isArray(payload.midiInputDevices) ? payload.midiInputDevices : prev.midiInputDevices,
          restoring: payload.restoring !== undefined ? Boolean(payload.restoring) : prev.restoring,
          restoreError: typeof payload.restoreError === "string" ? payload.restoreError : prev.restoreError,
          quarantine: Array.isArray(payload.quarantine) ? payload.quarantine : prev.quarantine,
        };
      });
    });
    return unsubChain;
  }, []);

  useEffect(() => {
    const unsubScan = subscribe(BACKEND_EVENTS.vst3ScanProgress, (payload) => {
      if (typeof payload !== "object" || payload == null) return;
      setScanState({
        active: Boolean(payload.active),
        current: Number(payload.current ?? 0),
        total: Number(payload.total ?? 0),
        currentFile: typeof payload.currentFile === "string" ? payload.currentFile : "",
        folder: typeof payload.folder === "string" ? payload.folder : "",
      });
    });
    return unsubScan;
  }, []);

  const handleInputChange = (next) => {
    setInput(next);
    emit(FRONTEND_EVENTS.setParameter, { id: PARAM_IDS.input, value: next });
  };

  const handleOutputChange = (next) => {
    setOutput(next);
    emit(FRONTEND_EVENTS.setParameter, { id: PARAM_IDS.output, value: next });
  };

  const handleResetClip = (target) => {
    emit(FRONTEND_EVENTS.resetClip, { target });
    setTransport((prev) => {
      const next = { ...prev };
      if (target === "all") {
        for (const key of Object.values(CLIP_KEYS)) next[key] = false;
      } else if (CLIP_KEYS[target]) {
        next[CLIP_KEYS[target]] = false;
      }
      return next;
    });
  };

  const handleMetronomeChange = (enabled) => {
    setTransport((prev) => ({ ...prev, metronomeEnabled: enabled }));
    emit(FRONTEND_EVENTS.setMetronome, { enabled });
  };

  const handleBpmChange = (next) => {
    setTransport((prev) => ({ ...prev, bpm: next }));
    emit(FRONTEND_EVENTS.setBpm, { bpm: next });
  };

  // Tap tempo (0049): send the tap's high-resolution timestamp; the backend
  // averages the last few taps and sets the BPM, and ignores taps while a
  // capture is active (the button is disabled then too).
  const handleTapTempo = () => {
    emit(FRONTEND_EVENTS.tapTempo, { t: performance.now() });
  };

  const handleTimeSignatureChange = (numerator, denominator) => {
    setTransport((prev) => ({
      ...prev,
      timeSignatureNumerator: numerator,
      timeSignatureDenominator: denominator,
    }));
    emit(FRONTEND_EVENTS.setTimeSignature, { numerator, denominator });
  };

  const handleClickSubdivisionChange = (subdivision) => {
    setTransport((prev) => ({ ...prev, clickSubdivision: subdivision }));
    emit(FRONTEND_EVENTS.setClickSubdivision, { subdivision });
  };

  const handleClickAccentsChange = (accents) => {
    setTransport((prev) => ({ ...prev, clickAccents: accents }));
    emit(FRONTEND_EVENTS.setClickAccents, { accents });
  };

  // Tuner / Analysis share one backend YIN pitch analysis. Selecting a tool
  // while the other is open switches the popover (the analysis stays running);
  // selecting the active tool again closes it and stops the analysis.
  const isAnalysisTool = (tool) => tool === "tuner" || tool === "analysis";

  const applyToolOpen = (open) => {
    setTransport((prev) => ({ ...prev, tunerOpen: open }));
    emit(FRONTEND_EVENTS.setTunerOpen, { enabled: open });
  };

  const handleToolToggle = (tool) => {
    const next = activeTool === tool ? null : tool;
    setActiveTool(next);
    applyToolOpen(isAnalysisTool(next));
  };

  const handleToolClose = () => {
    const tool = activeTool;
    setActiveTool(null);
    applyToolOpen(false);
    requestAnimationFrame(() => {
      document.querySelector(`.daw-topbar [data-tool="${tool}"]`)?.focus();
    });
  };

  // Dismiss the active tool popover on an outside pointer press (the ticket
  // asks for Escape/outside). Clicks on a tool button are left to that
  // button's own toggle so they don't fight.
  useEffect(() => {
    if (!activeTool) return undefined;
    const onPointerDown = (event) => {
      const target = event.target;
      if (target instanceof Element && target.closest(
        ".tuner-help, .scales-help, .chords-help, .tuner-popover, .scales-popover, .chords-popover",
      ))
        return;
      handleToolClose();
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    return () => document.removeEventListener("pointerdown", onPointerDown, true);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [activeTool]);

  const handleTunerReferenceChange = (pitch) => {
    setTransport((prev) => ({ ...prev, tunerReferencePitch: pitch }));
    emit(FRONTEND_EVENTS.setTunerReferencePitch, { pitch });
  };

  const handleTunerMonitorMuteChange = (enabled) => {
    setTransport((prev) => ({ ...prev, tunerMonitorMute: enabled }));
    emit(FRONTEND_EVENTS.setTunerMonitorMute, { enabled });
  };

  const handleCountInBeatsChange = (next) => {
    setTransport((prev) => ({ ...prev, countInBeats: next }));
    emit(FRONTEND_EVENTS.setCountInBeats, { beats: next });
  };

  const handleLoopLevelChange = (next) => {
    setTransport((prev) => ({ ...prev, loopLevel: next }));
    emit(FRONTEND_EVENTS.setLoopLevel, { level: next });
  };

  const handleDryLevelChange = (next) => {
    setTransport((prev) => ({ ...prev, dryLevel: next }));
    emit(FRONTEND_EVENTS.setDryLevel, { level: next });
  };

  const handleOverdubLevelChange = (next) => {
    setTransport((prev) => ({ ...prev, overdubLevel: next }));
    emit(FRONTEND_EVENTS.setOverdubLevel, { level: next });
  };

  const handleClipGuardChange = (enabled) => {
    setTransport((prev) => ({ ...prev, clipGuardEnabled: enabled }));
    emit(FRONTEND_EVENTS.setClipGuard, { enabled });
  };

  const handleClipGuardCeilingChange = (ceilingDb) => {
    setTransport((prev) => ({ ...prev, clipGuardCeiling: ceilingDb }));
    emit(FRONTEND_EVENTS.setClipGuardCeiling, { ceilingDb });
  };

  const handleMidiClockChange = (enabled) => {
    setTransport((prev) => ({ ...prev, midiClockEnabled: enabled }));
    emit(FRONTEND_EVENTS.setMidiClock, { enabled });
  };

  const handleMidiClockOnRecordChange = (enabled) => {
    setTransport((prev) => ({ ...prev, midiClockOnRecord: enabled }));
    emit(FRONTEND_EVENTS.setMidiClockOnRecord, { enabled });
  };

  const handleMidiDeviceChange = (device) => {
    setTransport((prev) => ({ ...prev, midiOutputDevice: device }));
    emit(FRONTEND_EVENTS.setMidiDevice, { device });
  };

  const handleClickDuringCaptureChange = (enabled) => {
    setTransport((prev) => ({ ...prev, clickDuringCapture: enabled }));
    emit(FRONTEND_EVENTS.setClickDuringCapture, { enabled });
  };

  const handleClickLevelChange = (next) => {
    setTransport((prev) => ({ ...prev, clickLevel: next }));
    emit(FRONTEND_EVENTS.setClickLevel, { level: next });
  };

  const handleLooperOverdubChange = (enabled) => {
    setTransport((prev) => ({ ...prev, looperOverdub: enabled }));
    emit(FRONTEND_EVENTS.setLooperOverdub, { enabled });
  };

  const handleRenameTag = (color, name) => {
    // Optimistic local update; the backend persists and echoes the map.
    setTagNames((prev) => {
      const next = { ...prev };
      const trimmed = String(name ?? "").trim();
      if (trimmed) next[color] = trimmed;
      else delete next[color];
      return next;
    });
    emit(FRONTEND_EVENTS.renameTag, { color, name: String(name ?? "") });
  };

  const handleCreateSetlist = (name) => emit(FRONTEND_EVENTS.createSetlist, { name });
  const handleRenameSetlist = (id, name) => emit(FRONTEND_EVENTS.renameSetlist, { id, name });
  const handleDeleteSetlist = (id) => emit(FRONTEND_EVENTS.deleteSetlist, { id });
  const handleToggleSnippetSetlist = (setlistId, snippetId, member) => {
    emit(member ? FRONTEND_EVENTS.addSnippetToSetlist : FRONTEND_EVENTS.removeSnippetFromSetlist,
         { setlistId, id: snippetId });
  };
  const handleSetSetlistOrder = (id, ids) => emit(FRONTEND_EVENTS.setSetlistOrder, { id, ids });

  // Song builder (0065): the active song is a frontend choice; a payload
  // that no longer contains it falls back to the first song (else none).
  // Reconcile only when the songs payload changes, so a just-created id is
  // never clobbered by the payload that predates it.
  const activeSongIdRef = useRef(activeSongId);
  activeSongIdRef.current = activeSongId;

  const handleActiveSongChange = (id) => {
    setActiveSongId(id ?? null);
    try {
      if (id) localStorage.setItem(ACTIVE_SONG_KEY, id);
      else localStorage.removeItem(ACTIVE_SONG_KEY);
    } catch {
      /* storage unavailable — keep the in-memory choice only */
    }
  };

  // Apply a document edit to App's songs state immediately, so the next edit
  // (a blur followed by a click, or two shortcuts in one turn) builds on the
  // new document instead of the prop that predates the backend echo. Takes
  // and activeTakeId are backend-owned (SongStore::mergeFrontendDocument):
  // keep the copy App already has for a matching section, so an optimistic
  // document can never resurrect a deleted take or clear the active one.
  const handleSongChange = (song) => {
    if (!song) return;
    setSongs((prev) => {
      const index = prev.findIndex((entry) => entry.id === song.id);
      const known = index >= 0 ? prev[index] : null;
      const sections = song.sections.map((section) => {
        const existing = known?.sections.find((entry) => entry.id === section.id);
        return existing
          ? { ...section, takes: existing.takes, activeTakeId: existing.activeTakeId }
          : section;
      });
      const merged = { ...song, sections };
      if (index < 0) return [...prev, merged];
      const next = [...prev];
      next[index] = merged;
      return next;
    });
  };

  useEffect(() => {
    const current = activeSongIdRef.current;
    if (songs.length === 0) {
      if (current !== null) handleActiveSongChange(null);
      return;
    }
    if (!songs.some((song) => song.id === current))
      handleActiveSongChange(songs[0].id);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [songs]);

  const playingSnippet = transport.playingSnippetId >= 0 ? snippets.find((s) => s.id === transport.playingSnippetId) : null;
  const playPositionSeconds = playingSnippet && playingSnippet.sampleRate > 0
    ? transport.playingPosition / playingSnippet.sampleRate
    : 0;

  // Restore progress for the splash: total = loaded slots + pending loads.
  const { pendingTotal, totalPlugins } = useMemo(() => {
    let pending = 0;
    let total = 0;
    for (const chain of vst3.chains) {
      const p = Number(chain.pending ?? 0);
      pending += p;
      total += (Array.isArray(chain.slots) ? chain.slots.length : 0) + p;
    }
    return { pendingTotal: pending, totalPlugins: total };
  }, [vst3.chains]);
  const restoreProgress = totalPlugins > 0 ? ((totalPlugins - pendingTotal) / totalPlugins) * 100 : 0;
  const restoringChains = vst3.chains
    .filter((chain) => Number(chain.pending ?? 0) > 0)
    .map((chain) => ({ id: chain.id, name: chain.name, pending: Number(chain.pending) }));

  // Restore ETA: the deferred restore is strictly serial (one slot per
  // message-loop turn), so a forward projection from observed throughput
  // is a fair "Xs left" while slots are still queued. When pendingTotal
  // hits 0 the last slot's saved state is being applied — a single
  // black-box operation with no progress source (C++ blocks inside the
  // plugin) — so the splash switches to an honest "applying saved state"
  // phase with a renderer-side elapsed clock instead of fake progress.
  const restoreStartedAt = useRef(null);
  useEffect(() => {
    if (vst3.restoring && restoreStartedAt.current === null)
      restoreStartedAt.current = Date.now();
    if (!vst3.restoring)
      restoreStartedAt.current = null;
  }, [vst3.restoring]);

  const restoredDone = Math.max(0, totalPlugins - pendingTotal);
  const etaSec = useMemo(() => {
    if (pendingTotal <= 0 || restoreStartedAt.current === null || restoredDone <= 0)
      return 0;
    const elapsedMs = Date.now() - restoreStartedAt.current;
    return Math.max(0, Math.round((elapsedMs / restoredDone) * pendingTotal / 1000));
  }, [pendingTotal, restoredDone, vst3.restoring]);

  // Drag-drop import (0024). The WebView can't expose a dropped file's
  // path, so read the bytes in JS and hand them to C++ as base64. The
  // FileChooser "Import audio…" path has no size limit; drops are capped.
  const importDroppedFiles = async (fileList) => {
    const files = Array.from(fileList ?? []);
    if (files.length === 0) return;

    const MAX_BYTES = 32 * 1024 * 1024;
    let queued = 0;

    for (const file of files) {
      if (file.size > MAX_BYTES) {
        setNotification({ level: "error", message: `${file.name} is too large to drop (over 32 MB) — use Import audio….` });
        continue;
      }
      try {
        const bytes = new Uint8Array(await file.arrayBuffer());
        let binary = "";
        const chunk = 0x8000;
        for (let i = 0; i < bytes.length; i += chunk)
          binary += String.fromCharCode(...bytes.subarray(i, i + chunk));
        emit(FRONTEND_EVENTS.importAudioData, { name: file.name, data: btoa(binary) });
        queued += 1;
      } catch {
        setNotification({ level: "error", message: `Could not read ${file.name}.` });
      }
    }

    if (queued > 0)
      setNotification({ level: "info", message: `Importing ${queued} file${queued === 1 ? "" : "s"}…` });
  };

  const handleLibraryDragOver = (event) => {
    event.preventDefault();
    event.dataTransfer.dropEffect = "copy";
    if (!dragActive) setDragActive(true);
  };

  const handleLibraryDragLeave = (event) => {
    if (!event.currentTarget.contains(event.relatedTarget)) setDragActive(false);
  };

  const handleLibraryDrop = (event) => {
    event.preventDefault();
    setDragActive(false);
    importDroppedFiles(event.dataTransfer?.files);
  };

  const [liveState, setLiveState] = useState({
    activeRigId: "",
    activeRigName: "",
    activeSceneIndex: -1,
    activeSongIndex: -1,
    scenes: [],
    stompboxes: [],
    rigs: [],
    midiBindings: [],
    midiLearnAction: "",
    chains: [],
  });

  const [jamState, setJamState] = useState(() => {
    const emptySteps = (note) => Array.from({ length: 16 }, () => ({
      active: false, note, velocity: 100, accent: false, gate: 0.5,
    }));
    const makeLane = (name, mode, midiChannel, defaultNote) => ({
      name,
      mode,
      targetKind: "chain",
      targetChainId: "chain0",
      midiChannel,
      defaultNote,
      muted: false,
      patterns: Array.from({ length: 4 }, () => ({
        lengthSteps: 16,
        steps: emptySteps(defaultNote),
      })),
    });
    return {
      running: false,
      activePattern: 0,
      queuedPattern: -1,
      currentStep: 0,
      activeSetId: "",
      activeSetName: "",
      sequencer: {
        lanes: [
          makeLane("Kick", "drum", 1, 36),
          makeLane("Hat", "drum", 2, 42),
          makeLane("Perc", "drum", 3, 39),
          makeLane("Bass", "melodic", 4, 36),
        ],
      },
      loopLanes: ["Bass", "Guitar", "Lead", "Texture"].map((name, index) => ({
        index, name, state: 0, lengthBars: 4, lengthSamples: 0,
        muted: false, queued: false, gainDb: 0, level: 0,
      })),
      sets: [],
      chains: [],
      midiBindings: [],
      midiLearnAction: "",
    };
  });

  useEffect(() => {
    const unsubLive = subscribe(BACKEND_EVENTS.liveState, (payload) => {
      if (payload && typeof payload === "object") setLiveState(payload);
    });
    const unsubJam = subscribe(BACKEND_EVENTS.jamState, (payload) => {
      if (payload && typeof payload === "object") setJamState(payload);
    });
    emit(FRONTEND_EVENTS.getLiveState);
    emit(FRONTEND_EVENTS.getJamState);
    return () => {
      unsubLive();
      unsubJam();
    };
  }, []);

  if (workspaceMode === "jam") {
    return (
      <>
        <JamMode
          iconUrl={iconUrl}
          jamState={jamState}
          transport={transport}
          theme={theme}
          onToggleTheme={toggleTheme}
          tunerOpen={activeTool === "tuner"}
          onToggleTuner={() => handleToolToggle("tuner", "header")}
          onCloseTuner={handleToolClose}
          onTunerReferenceChange={handleTunerReferenceChange}
          onTunerMonitorMuteChange={handleTunerMonitorMuteChange}
          onBpmChange={handleBpmChange}
          onTapTempo={handleTapTempo}
          onResetClip={handleResetClip}
          onSwitchWorkspace={setWorkspaceMode}
        />
        {createPortal(
          <Notification
            notification={notification}
            onDismiss={handleDismissNotification}
          />,
          document.body,
        )}
      </>
    );
  }

  if (workspaceMode === "stage") {
    return (
      <>
        <StageMode
          iconUrl={iconUrl}
          liveState={liveState}
          transport={transport}
          songs={songs}
          theme={theme}
          onToggleTheme={toggleTheme}
          tunerOpen={activeTool === "tuner"}
          onToggleTuner={() => handleToolToggle("tuner", "header")}
          onCloseTuner={handleToolClose}
          onTunerReferenceChange={handleTunerReferenceChange}
          onTunerMonitorMuteChange={handleTunerMonitorMuteChange}
          onExit={() => setWorkspaceMode("studio")}
          onSwitchWorkspace={setWorkspaceMode}
          onResetClip={handleResetClip}
        />
        {createPortal(
          <Notification
            notification={notification}
            onDismiss={handleDismissNotification}
          />,
          document.body,
        )}
      </>
    );
  }

  return (
    <main className="app daw-shell">
      <header className="daw-topbar">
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
              className="workspace-mode-btn is-active"
              aria-pressed="true"
            >
              Studio
            </button>
            <button
              type="button"
              className="workspace-mode-btn"
              aria-pressed="false"
              onClick={() => setWorkspaceMode("jam")}
              title="Switch to Jam Mode for live MIDI clock, 16-step techno sequencer, and 4-lane synced guitar/bass looping"
            >
              Jam
            </button>
            <button
              type="button"
              className="workspace-mode-btn"
              aria-pressed="false"
              onClick={() => setWorkspaceMode("stage")}
              title="Switch to Stage Mode for live performance, scenes, and MIDI footswitch control"
            >
              Stage
            </button>
          </div>
        </div>

        <HeaderControls
          input={input}
          onInputChange={handleInputChange}
          output={output}
          onOutputChange={handleOutputChange}
          bpm={transport.bpm}
          onBpmChange={handleBpmChange}
          onTapTempo={handleTapTempo}
          dryLevel={transport.dryLevel}
          onDryLevelChange={handleDryLevelChange}
          clipGuardEnabled={transport.clipGuardEnabled}
          clipGuardCeiling={transport.clipGuardCeiling}
          onClipGuardChange={handleClipGuardChange}
          onClipGuardCeilingChange={handleClipGuardCeilingChange}
          transport={transport}
          onResetClip={handleResetClip}
        />

        <div className="daw-topbar-right">
          <PracticeTools
            host="header"
            className="header-tools"
            activeTool={activeTool}
            toolHost="header"
            onToggle={handleToolToggle}
            onClose={handleToolClose}
            transport={transport}
            playingSnippet={playingSnippet}
            practice={practice}
            onPersistPractice={handlePersistPractice}
            chords={chords}
            onChordsChange={handleChordsChange}
            onTunerReferenceChange={handleTunerReferenceChange}
            onTunerMonitorMuteChange={handleTunerMonitorMuteChange}
          />
          <button
            type="button"
            className="header-tool theme-toggle-btn"
            onClick={toggleTheme}
            aria-label={theme === "dark" ? "Switch to light mode" : "Switch to dark mode"}
            title={theme === "dark" ? "Switch to light mode" : "Switch to dark mode"}
            aria-pressed={theme === "dark"}
          >
            {theme === "dark" ? <IconSun size={13} /> : <IconMoon size={13} />}
          </button>
        </div>
      </header>

      <div
        className={`daw-workspace ${draggingSplit ? `is-resizing-${draggingSplit}` : ""}`.trim()}
        style={{ "--daw-library-width": `${libraryWidth}px` }}
      >
        <div
          className={`daw-main ${fxCollapsed ? "is-fx-collapsed" : ""} ${fxHeight != null ? "is-fx-custom" : ""}`.trim()}
          data-mode={recordingMode}
        >
          <section className="daw-record-pane recording-section" aria-label="Recording">
            <div className="bp-section-head recording-section-head">
              <span className="section-index" aria-hidden="true">02</span>
              <h2 className="bp-section-title">Record</h2>
              <div className="record-tools">
                <div
                  className="recording-tabs"
                  role="tablist"
                  aria-label="Recording approach"
                  onKeyDown={handleRecordingTabsKeyDown}
                >
                  <button
                    type="button"
                    role="tab"
                    id="recording-tab-take"
                    aria-selected={recordingMode === "take"}
                    aria-controls="recording-panel-take"
                    tabIndex={recordingMode === "take" ? 0 : -1}
                    className={`recording-tab ${recordingMode === "take" ? "is-active" : ""}`}
                    onClick={() => handleRecordingModeChange("take")}
                  >
                    Take
                    {transport.takePending ? (
                      <span className="recording-tab-badge" title="Unsaved take — review it" aria-label="Unsaved take pending" />
                    ) : null}
                  </button>
                  <button
                    type="button"
                    role="tab"
                    id="recording-tab-loop"
                    aria-selected={recordingMode === "loop"}
                    aria-controls="recording-panel-loop"
                    tabIndex={recordingMode === "loop" ? 0 : -1}
                    className={`recording-tab ${recordingMode === "loop" ? "is-active" : ""}`}
                    onClick={() => handleRecordingModeChange("loop")}
                  >
                    Loop
                  </button>
                  <button
                    type="button"
                    role="tab"
                    id="recording-tab-song"
                    aria-selected={recordingMode === "song"}
                    aria-controls="recording-panel-song"
                    tabIndex={recordingMode === "song" ? 0 : -1}
                    className={`recording-tab ${recordingMode === "song" ? "is-active" : ""}`}
                    onClick={() => handleRecordingModeChange("song")}
                  >
                    Song
                    {transport.songCapture?.active ? (
                      <span className="recording-tab-badge" title="Recording a song section" aria-label="Song section recording" />
                    ) : null}
                  </button>
                </div>
              </div>
            </div>

            <div className="recording-sync-row">
              <SyncControls
                metronomeEnabled={transport.metronomeEnabled !== false}
                onMetronomeChange={handleMetronomeChange}
                clickLevel={transport.clickLevel}
                onClickLevelChange={handleClickLevelChange}
                clickDuringCapture={transport.clickDuringCapture !== false}
                onClickDuringCaptureChange={handleClickDuringCaptureChange}
                clickParams={transport}
                clickSubdivision={transport.clickSubdivision}
                onClickSubdivisionChange={handleClickSubdivisionChange}
                clickAccents={transport.clickAccents}
                onClickAccentsChange={handleClickAccentsChange}
                timeSignatureNumerator={transport.timeSignatureNumerator}
                timeSignatureDenominator={transport.timeSignatureDenominator}
                onTimeSignatureChange={handleTimeSignatureChange}
                midiClockEnabled={Boolean(transport.midiClockEnabled)}
                onMidiClockChange={handleMidiClockChange}
                midiClockOnRecord={Boolean(transport.midiClockOnRecord)}
                onMidiClockOnRecordChange={handleMidiClockOnRecordChange}
                midiOutputDevice={transport.midiOutputDevice}
                midiOutputDeviceList={transport.midiOutputDeviceList}
                onMidiDeviceChange={handleMidiDeviceChange}
                captureStemsEnabled={Boolean(transport.captureStemsEnabled)}
                onCaptureStemsChange={(enabled) => emit(FRONTEND_EVENTS.setCaptureStems, { enabled })}
                saveDryEnabled={Boolean(transport.saveDryEnabled)}
                onSaveDryChange={(enabled) => emit(FRONTEND_EVENTS.setSaveDry, { enabled })}
              />
            </div>

            <div className="bp-section-body">
              {recordingMode === "take" ? (
                <div id="recording-panel-take" className="recording-panel" role="tabpanel" aria-labelledby="recording-tab-take">
                  <Transport
                    transport={transport}
                    bpm={transport.bpm}
                    countInBeats={transport.countInBeats}
                    onCountInBeatsChange={handleCountInBeatsChange}
                    onResetClip={handleResetClip}
                  />

                  <TakeReview transport={transport} />
                </div>
              ) : recordingMode === "loop" ? (
                <div id="recording-panel-loop" className="recording-panel" role="tabpanel" aria-labelledby="recording-tab-loop">
                  <Looper
                    transport={transport}
                    onOverdubChange={handleLooperOverdubChange}
                    onLoopLevelChange={handleLoopLevelChange}
                    onOverdubLevelChange={handleOverdubLevelChange}
                    onResetClip={handleResetClip}
                  />
                </div>
              ) : (
                <div id="recording-panel-song" className="recording-panel" role="tabpanel" aria-labelledby="recording-tab-song">
                  <ErrorBoundary>
                    <Song
                      songs={songs}
                      snippets={snippets}
                      transport={transport}
                      activeSongId={activeSongId}
                      onActiveSongChange={handleActiveSongChange}
                      onSongChange={handleSongChange}
                    />
                  </ErrorBoundary>
                </div>
              )}
            </div>
          </section>

          {!fxCollapsed ? (
            <div
              className={`daw-splitter daw-splitter--h ${draggingSplit === "fx" ? "is-active" : ""}`}
              role="separator"
              aria-orientation="horizontal"
              aria-label="Resize FX chains rack height"
              aria-valuemin={88}
              aria-valuemax={540}
              aria-valuenow={fxHeight ?? 260}
              tabIndex={0}
              title="Drag to resize FX chains rack (double-click to auto-balance)"
              onPointerDown={beginFxResize}
              onDoubleClick={() => { setFxHeight(null); try { localStorage.setItem("bp:fxHeight", "auto"); } catch { /* ignore */ } }}
              onKeyDown={(e) => {
                const cur = fxHeight ?? 260;
                if (e.key === "ArrowUp") { e.preventDefault(); const n = Math.min(540, cur + 20); setFxHeight(n); persistSplit("bp:fxHeight", n); }
                else if (e.key === "ArrowDown") { e.preventDefault(); const n = Math.max(88, cur - 20); setFxHeight(n); persistSplit("bp:fxHeight", n); }
              }}
            />
          ) : null}

          <div
            className={`daw-fx-dock ${fxCollapsed ? "is-collapsed" : ""}`}
            style={fxCollapsed || fxHeight == null ? undefined : { height: `${fxHeight}px` }}
          >
            <ErrorBoundary>
              <PluginChain
                chainState={{
                  chains: vst3.chains,
                  openEditors: vst3.openEditors,
                  chainPresets: vst3.chainPresets,
                  restoring: vst3.restoring,
                  midiInputDevices: vst3.midiInputDevices,
                }}
                inputChannels={vst3.inputChannels}
                chainLevels={transport.chainLevels}
                availablePlugins={vst3.available}
                defaultFolder={vst3.defaultFolder}
                scanState={scanState}
                collapsed={fxCollapsed}
                onToggleCollapse={handleToggleFxCollapsed}
              />
            </ErrorBoundary>
          </div>
        </div>

        <div
          className={`daw-splitter daw-splitter--v ${draggingSplit === "library" ? "is-active" : ""}`}
          role="separator"
          aria-orientation="vertical"
          aria-label="Resize Library rail width"
          aria-valuemin={190}
          aria-valuemax={560}
          aria-valuenow={libraryWidth}
          tabIndex={0}
          title="Drag to resize Library panel (double-click to reset)"
          onPointerDown={beginLibraryResize}
          onDoubleClick={() => { setLibraryWidth(340); persistSplit("bp:libraryWidth", 340); }}
          onKeyDown={(e) => {
            if (e.key === "ArrowLeft") { e.preventDefault(); const n = Math.min(560, libraryWidth + 20); setLibraryWidth(n); persistSplit("bp:libraryWidth", n); }
            else if (e.key === "ArrowRight") { e.preventDefault(); const n = Math.max(190, libraryWidth - 20); setLibraryWidth(n); persistSplit("bp:libraryWidth", n); }
          }}
        />

        <aside
          className={`daw-library-rail ${dragActive ? "is-drag-target" : ""}`}
          aria-label="Library"
          onDragOver={handleLibraryDragOver}
          onDragEnter={handleLibraryDragOver}
          onDragLeave={handleLibraryDragLeave}
          onDrop={handleLibraryDrop}
        >
          <div className="daw-library-head">
            <div className="daw-library-title-row">
              <span className="section-index" aria-hidden="true">04</span>
              <h2 className="bp-section-title">Library</h2>
              <button
                type="button"
                className="btn btn-sm library-import-btn"
                onClick={() => emit(FRONTEND_EVENTS.importAudio)}
                title="Import WAV/AIFF/FLAC/OGG/MP3 files into the library"
              >
                <IconArrowDown size={13} />
                Import audio…
              </button>
            </div>
            <ErrorBoundary>
              <LibraryFolderRow
                folder={transport.libraryFolder}
                error={transport.lastSaveError}
              />
            </ErrorBoundary>
          </div>
          <div className="daw-library-body">
            <ErrorBoundary>
              <SnippetList
                snippets={snippets}
                tagNames={tagNames}
                setlists={setlists}
                onRenameTag={handleRenameTag}
                onCreateSetlist={handleCreateSetlist}
                onRenameSetlist={handleRenameSetlist}
                onDeleteSetlist={handleDeleteSetlist}
                onToggleSnippetSetlist={handleToggleSnippetSetlist}
                onSetSetlistOrder={handleSetSetlistOrder}
                playingSnippetId={transport.playingSnippetId}
                playingSnippetDry={Boolean(transport.playingSnippetDry)}
                playPositionSeconds={playPositionSeconds}
                melodyPlayingSource={transport.melodyPlayingSource}
                melodyPlayingId={transport.melodyPlayingId}
                loopHasLoop={Number(transport.audioLoopLength) > 0}
                onLoadIntoLooper={handleLoadIntoLooper}
                folder={transport.libraryFolder}
              />
            </ErrorBoundary>
          </div>
        </aside>
      </div>

      {createPortal(
        <Notification
          notification={notification}
          onDismiss={handleDismissNotification}
        />,
        document.body,
      )}

      {createPortal(
        <SplashScreen
          visible={splashPhase !== "hidden"}
          leaving={splashPhase === "leaving"}
          restoring={Boolean(vst3.restoring)}
          snapshotReceived={chainSnapshotReceived}
          progress={restoreProgress}
          remaining={pendingTotal}
          total={totalPlugins}
          etaSec={etaSec}
          chains={restoringChains}
          error={vst3.restoreError}
        />,
        document.body,
      )}

      <footer className="daw-statusbar">
        <span className="app-footer-note">
          Takes stay in memory until you save or discard them — pick a library folder so saves have a destination.
        </span>
        <div className="daw-statusbar-actions">
          <details className={`plugins-help ${vst3.quarantine.length > 0 ? "has-warning" : ""}`}>
            <summary title="Discovered plugins and quarantine">Plugins</summary>
            <PluginManager
              plugins={vst3.available}
              quarantine={vst3.quarantine}
              scanState={scanState}
              onRescan={() => emit(FRONTEND_EVENTS.scanVst3Folder)}
              onClearQuarantine={(file) => emit(FRONTEND_EVENTS.clearPluginQuarantine, { file })}
            />
          </details>
          <details className={`diagnostics-help ${vst3.restoreError ? "has-warning" : ""}`}>
            <summary title="Crash and restore diagnostics">Diagnostics</summary>
            <div className="diagnostics-panel" role="group" aria-label="Diagnostics">
              {vst3.restoreError ? (
                <p className="diagnostics-warning">Last chain restore: {vst3.restoreError}</p>
              ) : null}
              <div className="diagnostics-actions">
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={() => emit(FRONTEND_EVENTS.copyDiagnostics)}
                >
                  Copy diagnostics
                </button>
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={() => emit(FRONTEND_EVENTS.openDiagnosticsFolder)}
                >
                  Open folder
                </button>
              </div>
              <p className="diagnostics-hint">
                App and OS version, crash info, restore errors and the plugin quarantine — no audio
                or personal files. For full crash dumps, the copied report includes the elevated WER
                LocalDumps command.
              </p>
            </div>
          </details>
        </div>
      </footer>
    </main>
  );
}
