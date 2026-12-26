// Bridge helpers — every interaction with the JUCE backend goes through here.
//
// Chain events carry a "chain" field that is a stable chain id
// ("chain0", "chain1", …). Chains are independent parallel processors
// of the input: each selects which input channels feed it (none /
// left / right / both), whether it receives the MIDI buffer, and
// whether its output is included in take/loop captures. See
// PluginChain.h and PluginProcessor.h for the details.

export const FRONTEND_EVENTS = {
  setParameter: "frontendSetParameter",
  startRecording: "frontendStartRecording",
  stopRecording: "frontendStopRecording",
  // Take review: { enabled, startSample? } plays the selected take from an
  // absolute source sample (absent = trim start).
  setTakePlayback: "frontendSetTakePlayback",
  setTakePlaybackPosition: "frontendSetTakePlaybackPosition", // { position }
  setTakeTrim: "frontendSetTakeTrim", // { startSample, endSample }, end exclusive
  takeUndo: "frontendTakeUndo", // Undo the last completed take overdub.
  // Take-recorder overdub: { enabled } layers the next record over the
  // selected take instead of adding a new one (session-only).
  setTakeOverdub: "frontendSetTakeOverdub",
  // { id } — save/delete a take; { id } selects one; discardAllTakes
  // empties the stack.
  saveTake: "frontendSaveTake",
  discardTake: "frontendDiscardTake",
  selectTake: "frontendSelectTake",
  discardAllTakes: "frontendDiscardAllTakes",
  // Melody extraction (0054): { id } analyses the selected take's melody;
  // { enabled, startSample? } auditions it with the built-in synth (a
  // startSample auditions from that note; -1/absent plays from the top).
  analyzeTakeMelody: "frontendAnalyzeTakeMelody",
  setMelodyPlayback: "frontendSetMelodyPlayback",
  // Library-snippet melody (0054 follow-up): { id } analyses an existing
  // snippet's melody; { id, enabled, startSample? } auditions it.
  analyzeSnippetMelody: "frontendAnalyzeSnippetMelody",
  setSnippetMelodyPlayback: "frontendSetSnippetMelodyPlayback",
  startPlayback: "frontendStartPlayback",
  stopPlayback: "frontendStopPlayback",
  // { position } — jump the currently-playing snippet to a sample offset
  // (waveform click/drag seek on a library snippet card).
  setPlaybackPosition: "frontendSetPlaybackPosition",
  updateSnippet: "frontendUpdateSnippetMeta",
  // Organisational colour tag for a snippet: { id, color } where
  // color is one of the 8 palette keys or "" to clear.
  setSnippetColor: "frontendSetSnippetColor",
  // { id, favourite } — toggle the user favourite (star) flag.
  setSnippetFavourite: "frontendSetSnippetFavourite",
  // Non-destructive playback trim for a snippet: { id, gainDb } (-24..+24 dB).
  setSnippetGain: "frontendSetSnippetGain",
  // { id } — set the trim so the snippet peak lands at -1 dBFS.
  normalizeSnippet: "frontendNormalizeSnippet",
  deleteSnippet: "frontendDeleteSnippet",
  detectSnippetKey: "frontendDetectSnippetKey",
  saveSnippet: "frontendSaveSnippet",
  // { id } — export a snippet to a chosen file (WAV/AIFF/FLAC), baking the
  // non-destructive gainDb trim into the exported file.
  exportSnippet: "frontendExportSnippet",
  // Per-chain stem capture (0038): { enabled } toggles session-only stem
  // capture; { source } ("take" | "loop") exports the latest capture's
  // stems as one file per chain (+ dry).
  setCaptureStems: "frontendSetCaptureStems",
  exportStems: "frontendExportStems",
  // Companion dry / DI capture (0069): { enabled } toggles persisted DI
  // capture; setTakeReviewDry { enabled } switches take-review Wet/Dry;
  // exportSnippetDry { id } and exportSongTakeDry { songId, sectionId, takeId }
  // export the companion 24-bit DI audio.
  setSaveDry: "frontendSetSaveDry",
  setTakeReviewDry: "frontendSetTakeReviewDry",
  exportSnippetDry: "frontendExportSnippetDry",
  exportSongTakeDry: "frontendExportSongTakeDry",
  saveLoop: "frontendSaveLoop",
  // { id } — load a library snippet into the looper as the current loop
  // (resampled to the session rate). Non-destructive; saving the overdubbed
  // loop makes a new "<source> overdub" snippet (0056).
  loadSnippetIntoLooper: "frontendLoadSnippetIntoLooper",
  revealSnippet: "frontendRevealSnippet",
  chooseLibraryFolder: "frontendChooseLibraryFolder",
  openLibraryFolder: "frontendOpenLibraryFolder",
  refreshLibrary: "frontendRefreshLibrary",
  // { } — copy an audio-free diagnostics report (versions, crash-info,
  // restore errors, quarantine) to the clipboard, or open the folder
  // that holds crash-info.txt / BluePrinter.properties.
  copyDiagnostics: "frontendCopyDiagnostics",
  openDiagnosticsFolder: "frontendOpenDiagnosticsFolder",
  // Import external audio: `importAudio` opens a multi-select file
  // chooser, `importAudioData { name, data }` imports one dropped file
  // whose bytes the WebView read (base64; no path is available).
  importAudio: "frontendImportAudio",
  importAudioData: "frontendImportAudioData",
  // Request a fresh snippet snapshot from the backend. Fired once
  // when the React app mounts, because the snippets loaded from
  // disk in the processor's constructor arrive before the editor
  // listener is registered, so the notification is lost.
  getSnippets: "frontendGetSnippets",
  // { color, name } — a user name for a snippet colour tag (empty
  // name resets to the built-in label). Persisted in the properties
  // file, shipped back with every library snapshot as `tagNames`.
  renameTag: "frontendRenameTag",
  // Named setlists (0035): ordered groups of snippets stored in the
  // properties file and shipped with every snippets payload as `setlists`.
  createSetlist: "frontendCreateSetlist",             // { name, ids? }
  renameSetlist: "frontendRenameSetlist",             // { id, name }
  deleteSetlist: "frontendDeleteSetlist",             // { id }
  addSnippetToSetlist: "frontendAddSnippetToSetlist", // { setlistId, id }
  removeSnippetFromSetlist: "frontendRemoveSnippetFromSetlist", // { setlistId, id }
  setSetlistOrder: "frontendSetSetlistOrder",         // { id, ids }
  // Bulk selection actions (0035): one snapshot each.
  setSnippetsColor: "frontendSetSnippetsColor",       // { ids, color }
  deleteSnippets: "frontendDeleteSnippets",           // { ids }
  addSnippetsToSetlist: "frontendAddSnippetsToSetlist", // { setlistId, ids }
  // Song builder (0065): { song } upserts a planning document (sections,
  // chords, one linked recording per section); { id } deletes one. The song
  // array rides the existing snippets payload as `songs`.
  saveSong: "frontendSaveSong",
  saveSongNow: "frontendSaveSongNow",
  deleteSong: "frontendDeleteSong",
  // Song v2 (0068): recording writes into the song folder (no library
  // snippet); take/section actions are explicit so no document save can
  // delete audio. The songs array rides the snippets payload.
  startSongCapture: "frontendStartSongCapture",
  stopSongCapture: "frontendStopSongCapture",
  cancelSongCapture: "frontendCancelSongCapture",
  setSongTakeActive: "frontendSetSongTakeActive",
  deleteSongTake: "frontendDeleteSongTake",
  importSongTake: "frontendImportSongTake",
  deleteSongSection: "frontendDeleteSongSection",
  playSong: "frontendPlaySong",
  stopSong: "frontendStopSong",
  exportSong: "frontendExportSong",
  openSongFolder: "frontendOpenSongFolder",
  setMetronome: "frontendSetMetronome",
  setBpm: "frontendSetBpm",
  // { t } — a tap at a monotonic timestamp (ms) for tap tempo. The backend
  // averages the last few taps and sets the BPM; ignored during a capture.
  tapTempo: "frontendTapTempo",
  // Notated meter: { numerator, denominator } (e.g. { 6, 8 }). BPM stays a
  // quarter-note tempo; an eighth beat is half a quarter.
  setTimeSignature: "frontendSetTimeSignature",
  setCountInBeats: "frontendSetCountInBeats",
  // Monitor-only playback level for the looper in dB (-60..+12).
  // { level }
  setLoopLevel: "frontendSetLoopLevel",
  // Direct dry pass-through in dB (-60..0, 0 = unity), applied to both
  // the monitor and the capture. { level }
  setDryLevel: "frontendSetDryLevel",
  // Overdub trim in dB (-60..0) applied to each new layer before it is
  // mixed into the loop. { level }
  setOverdubLevel: "frontendSetOverdubLevel",
  // Monitor/output soft-clip guard (0048). { enabled } turns it on;
  // { ceilingDb } is the dBFS ceiling (-12..0, default -1). Monitor-only:
  // it never changes the print.
  setClipGuard: "frontendSetClipGuard",
  setClipGuardCeiling: "frontendSetClipGuardCeiling",
  // Clear a latched clip indicator: { target } is one of
  // "input" | "record" | "output" | "loop" | "all".
  resetClip: "frontendResetClip",
  // Click sound tuning popup: { pitch, accentPitch, decay, volume,
  // accentVolume, noise } — all values sent on every change.
  setClickParams: "frontendSetClickParams",
  // Master click level in dB (-60..0; minimum mutes), monitor-only. { level }
  setClickLevel: "frontendSetClickLevel",
  // Dedicated click output pair: { outputOffset } — 0 = Out 1-2, 2 = Out 3-4, …
  setClickOutput: "frontendSetClickOutput",
  // Click rhythm (0050): { subdivision } (0 = off, 2/3/4 per beat) and
  // { accents: [bool…] } (one per beat of the current meter).
  setClickSubdivision: "frontendSetClickSubdivision",
  setClickAccents: "frontendSetClickAccents",
  setMidiClock: "frontendSetMidiClock",
  // { enabled } — when on (and the MIDI clock toggle is on), the clock
  // doesn't free-run: it starts when a take or loop capture begins
  // (count-in included) and stops when it ends.
  setMidiClockOnRecord: "frontendSetMidiClockOnRecord",
  setMidiDevice: "frontendSetMidiDevice",
  // Header-level click-during-capture gate: { enabled } — false = the
  // click only plays during count-ins, silent through takes and loop
  // captures. Shared by the take recorder and the looper.
  setClickDuringCapture: "frontendSetClickDuringCapture",
  // Song rehearsal (0066): { enabled, startSample? } — the click-only
  // transport over the song's arrangement. Starts at startSample (the section
  // start plus the one-bar count-in), or stops with { enabled: false }.
  setPracticeRunning: "frontendSetPracticeRunning",
  setLooperRecording: "frontendSetLooperRecording",
  setLooperPlaying: "frontendSetLooperPlaying",
  setLooperLooping: "frontendSetLooperLooping",
  // { enabled } — overdub mode: with a loop captured and looping on,
  // record layers the new input over the loop instead of replacing it.
  setLooperOverdub: "frontendSetLooperOverdub",
  // Session-only loop playback mode (0036), both default off. Reverse
  // plays the cropped window backwards; half-speed is tape-style
  // (octave-down). Ignored while an overdub captures.
  setLoopReverse: "frontendSetLoopReverse",
  setLoopHalfSpeed: "frontendSetLoopHalfSpeed",
  // Built-in tuner (0034): { enabled } opens/closes the popover (starts the
  // analysis worker), { pitch } sets the reference (Hz), { enabled } mutes the
  // monitor only.
  setTunerOpen: "frontendSetTunerOpen",
  setTunerReferencePitch: "frontendSetTunerReferencePitch",
  setTunerMonitorMute: "frontendSetTunerMonitorMute",
  setLooperCountIn: "frontendSetLooperCountIn",
  // Fixed capture length: { bars } — 0 = Free, else the capture auto-stops
  // after exactly that many bars (1/2/4/8).
  setLooperLengthBars: "frontendSetLooperLengthBars",
  // Crop the captured loop: { startBeats, endBeats } in whole beats
  // (4 per bar at the current BPM).
  setLoopCrop: "frontendSetLoopCrop",
  clearLoop: "frontendClearLoop",
  // Loop layer undo/redo (0030), session-only. Undo restores the loop to
  // before the last overdub layer; redo re-applies it.
  loopUndo: "frontendLoopUndo",
  loopRedo: "frontendLoopRedo",
  addVst3: "frontendAddVst3",
  removeVst3: "frontendRemoveVst3",
  moveVst3: "frontendMoveVst3",
  setVst3Bypass: "frontendSetVst3Bypass",
  setVst3MidiPass: "frontendSetVst3MidiPass",
  openVst3Editor: "frontendOpenVst3Editor",
  closeVst3Editor: "frontendCloseVst3Editor",
  scanVst3Folder: "frontendScanVst3Folder",
  getVst3Chain: "frontendGetVst3Chain",
  blockVst3Plugin: "frontendBlockVst3Plugin",
  unblockVst3Plugin: "frontendUnblockVst3Plugin",
  // { file } — clear a plugin-quarantine entry (Plugin manager, 0040) so the
  // plugin can be retried (re-added from a chain).
  clearPluginQuarantine: "frontendClearPluginQuarantine",
  // Chain lifecycle. "chain" fields are chain ids; addChain takes
  // { name?, inputs?: [0..7], wantsMidi?, recordOnCapture? }.
  addChain: "frontendAddChain",
  removeChain: "frontendRemoveChain",
  // { chain, delta } — delta is in chain positions (-1 earlier, +1 later).
  moveChain: "frontendMoveChain",
  renameChain: "frontendRenameChain",
  setChainInputs: "frontendSetChainInputs",
  setChainOutput: "frontendSetChainOutput",
  setChainRecord: "frontendSetChainRecord",
  // Chain mix controls: volume in dB (-60..+12), mute, and the MIDI
  // channel filter (channels: [1..16]).
  setChainVolume: "frontendSetChainVolume",
  setChainMute: "frontendSetChainMute",
  // Monitor-only solo/mute: { chain, solo } / { chain, muted }. These
  // change what is heard, never the capture.
  setChainMonitorSolo: "frontendSetChainMonitorSolo",
  setChainMonitorMute: "frontendSetChainMonitorMute",
  setChainMidiChannels: "frontendSetChainMidiChannels",
  setChainMidiInputDevice: "frontendSetChainMidiInputDevice",
  // Organisational colour for a chain: { chain, color } where color is
  // one of the 8 palette keys or "" to clear.
  setChainColor: "frontendSetChainColor",
  // Named chain presets (0033): save { chain, name, overwrite }, load
  // { chain, file }, rename { file, name, overwrite }, delete { file }.
  // `file` is the preset's stable id (a sanitised file stem); the list
  // rides the chain snapshot as `chainPresets`.
  saveChainPreset: "frontendSaveChainPreset",
  loadChainPreset: "frontendLoadChainPreset",
  renameChainPreset: "frontendRenameChainPreset",
  deleteChainPreset: "frontendDeleteChainPreset",
  // { dWidth } — device-pixel width delta from the corner resize grip.
  resizeEditor: "frontendResizeEditor",
  // { enabled } — standalone-only maximise/restore (0060). Grows the
  // top-level window to the largest aspect-correct size that fits the
  // display work area (the OS title bar stays). Hidden in DAW hosts.
  setMaximised: "frontendSetMaximised",
  // Stage Mode & Live Rigs (0071).
  getLiveState: "frontendGetLiveState",
  liveSelectScene: "frontendLiveSelectScene",
  liveCaptureScene: "frontendLiveCaptureScene",
  liveUpdateScene: "frontendLiveUpdateScene",
  liveDeleteScene: "frontendLiveDeleteScene",
  liveToggleStompbox: "frontendLiveToggleStompbox",
  liveSetStompbox: "frontendLiveSetStompbox",
  liveClearStompbox: "frontendLiveClearStompbox",
  liveSaveRig: "frontendLiveSaveRig",
  liveUpdateRigMeta: "frontendLiveUpdateRigMeta",
  liveLoadRig: "frontendLiveLoadRig",
  liveDeleteRig: "frontendLiveDeleteRig",
  liveMidiLearnStart: "frontendLiveMidiLearnStart",
  liveMidiLearnCancel: "frontendLiveMidiLearnCancel",
  liveMidiClearBinding: "frontendLiveMidiClearBinding",
  liveNavigate: "frontendLiveNavigate",
  liveSelectSong: "frontendLiveSelectSong",
  // Jam Mode (0074).
  getJamState: "frontendGetJamState",
  jamSetRunning: "frontendJamSetRunning",
  jamQueuePattern: "frontendJamQueuePattern",
  jamSetPatternChain: "frontendJamSetPatternChain", // { enabled?: bool, pattern?: int, bars?: int }
  jamToggleStep: "frontendJamToggleStep",
  jamSetStep: "frontendJamSetStep",
  jamSetPatternLength: "frontendJamSetPatternLength",
  jamClearPattern: "frontendJamClearPattern",
  jamGeneratePattern: "frontendJamGeneratePattern",
  jamSetLaneConfig: "frontendJamSetLaneConfig",
  jamSetLaneMuted: "frontendJamSetLaneMuted",
  jamPreviewNote: "frontendJamPreviewNote",
  jamAddLane: "frontendJamAddLane",
  jamRemoveLane: "frontendJamRemoveLane",
  jamTogglePolyNote: "frontendJamTogglePolyNote",
  jamSetPolyNote: "frontendJamSetPolyNote",
  jamTransposePattern: "frontendJamTransposePattern", // { lane, pattern, semitones }
  jamCopyBar: "frontendJamCopyBar", // { lane, pattern, srcBar, dstBar }
  jamSetRecordLane: "frontendJamSetRecordLane",
  jamLoopRecord: "frontendJamLoopRecord",
  jamLoopPlayToggle: "frontendJamLoopPlayToggle",
  jamLoopSetBars: "frontendJamLoopSetBars",
  jamLoopSetMuted: "frontendJamLoopSetMuted",
  jamLoopSetGainDb: "frontendJamLoopSetGainDb",
  jamLoopClear: "frontendJamLoopClear",
  jamLoopSetName: "frontendJamLoopSetName",
  jamSaveSet: "frontendJamSaveSet",
  jamUpdateSetMeta: "frontendJamUpdateSetMeta",
  jamLoadSet: "frontendJamLoadSet",
  jamDeleteSet: "frontendJamDeleteSet",
  jamBounceToLibrary: "frontendJamBounceToLibrary",
  jamExportStems: "frontendJamExportStems",
};

export const BACKEND_EVENTS = {
  parameters: "backendParameters",
  snippets: "backendSnippets",
  transport: "backendTransport",
  notify: "backendNotify",
  vst3Chain: "backendVst3Chain",
  vst3ScanProgress: "backendVst3ScanProgress",
  vst3LoadFailed: "backendVst3LoadFailed",
  liveState: "backendLiveState",
  jamState: "backendJamState",
};

export function getBackend() {
  return window.__JUCE__?.backend;
}

export function getInitialData() {
  return window.__JUCE__?.initialisationData ?? {};
}

export function emit(event, data = {}) {
  const backend = getBackend();
  if (!backend?.emitEvent) return;
  backend.emitEvent(event, data);
}

export function subscribe(event, callback) {
  const backend = getBackend();
  if (!backend?.addEventListener) return () => {};

  const token = backend.addEventListener(event, (payload) => {
    try {
      callback(payload);
    } catch (err) {
      console.error("[BluePrinter] listener error for", event, err);
    }
  });

  return () => {
    if (backend.removeEventListener && token !== undefined) {
      backend.removeEventListener(token);
    }
  };
}
