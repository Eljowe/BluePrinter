#pragma once

#include <JuceHeader.h>
#include "PluginProcessor.h"

// A WebBrowserComponent that reports when a page has finished loading. The
// editor keeps this component hidden (painting its own branded splash)
// until the page commits: WebView2 cold start (Edge process spawn + bundle
// load) otherwise shows a blank window with no sign the app is alive.
class BluePrinterWebViewComponent : public juce::WebBrowserComponent
{
public:
    using juce::WebBrowserComponent::WebBrowserComponent;

    std::function<void()> onPageFinishedLoading;

private:
    void pageFinishedLoading (const juce::String& url) override
    {
        if (onPageFinishedLoading)
            onPageFinishedLoading();

        juce::WebBrowserComponent::pageFinishedLoading (url);
    }
};

class BluePrinterWebViewEditor : public juce::AudioProcessorEditor
                              , private juce::AudioProcessorValueTreeState::Listener
                              , private BluePrinterAudioProcessor::Listener
                              , private juce::AsyncUpdater
                              , private juce::Timer
{
public:
    explicit BluePrinterWebViewEditor(BluePrinterAudioProcessor&);
    ~BluePrinterWebViewEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    // Event names shared with the React frontend.
    static constexpr const char* paramGain = "Gain";
    // The output param ID is retained as "PlaybackVolume" for saved-state
    // compatibility; it is now the master monitor Output gain (dB).
    static constexpr const char* paramOutput = "PlaybackVolume";

    // Fixed design size the React UI is laid out at. The editor window is
    // resizable with this aspect ratio locked; the WebView scales the whole
    // interface to fill the window (see UiScale.jsx). Limits allow 0.7x-2x.
    static constexpr int designWidth  = 960;
    static constexpr int designHeight = 700;
    static constexpr int minDesignWidth  = 576;   // 0.6x
    static constexpr int minDesignHeight = 420;   // 0.6x
    static constexpr int maxDesignWidth  = 1920;  // 2x
    static constexpr int maxDesignHeight = 1400;  // 2x
    static constexpr double designAspect = static_cast<double> (designWidth)
                                         / static_cast<double> (designHeight);

    static constexpr const char* frontendSetParameterEvent     = "frontendSetParameter";
    static constexpr const char* frontendStartRecordingEvent   = "frontendStartRecording";
    static constexpr const char* frontendStopRecordingEvent    = "frontendStopRecording";
    static constexpr const char* frontendSetTakePlaybackEvent  = "frontendSetTakePlayback";
    static constexpr const char* frontendSetTakePlaybackPositionEvent = "frontendSetTakePlaybackPosition";
    static constexpr const char* frontendSetTakeTrimEvent = "frontendSetTakeTrim";
    static constexpr const char* frontendTakeUndoEvent = "frontendTakeUndo";
    static constexpr const char* frontendSetTakeOverdubEvent   = "frontendSetTakeOverdub";
    // { id } — save/delete a specific take (falls back to the selected take).
    static constexpr const char* frontendSaveTakeEvent         = "frontendSaveTake";
    static constexpr const char* frontendDiscardTakeEvent      = "frontendDiscardTake";
    // { id } — select a take; discard every take.
    static constexpr const char* frontendSelectTakeEvent       = "frontendSelectTake";
    static constexpr const char* frontendDiscardAllTakesEvent  = "frontendDiscardAllTakes";
    // Melody extraction (0054): { id } analyses the selected take's melody;
    // { enabled } auditions it with the built-in synth.
    static constexpr const char* frontendAnalyzeTakeMelodyEvent = "frontendAnalyzeTakeMelody";
    static constexpr const char* frontendSetMelodyPlaybackEvent = "frontendSetMelodyPlayback";
    // Library-snippet melody (0054 follow-up): { id } analyses an existing
    // snippet's melody; { id, enabled, startSample? } auditions it from the card.
    static constexpr const char* frontendAnalyzeSnippetMelodyEvent    = "frontendAnalyzeSnippetMelody";
    static constexpr const char* frontendSetSnippetMelodyPlaybackEvent = "frontendSetSnippetMelodyPlayback";
    static constexpr const char* frontendStartPlaybackEvent    = "frontendStartPlayback";
    static constexpr const char* frontendStopPlaybackEvent     = "frontendStopPlayback";
    // { position } — jump the currently-playing snippet to a sample offset
    // (waveform click/drag seek in the library Takes list).
    static constexpr const char* frontendSetPlaybackPositionEvent = "frontendSetPlaybackPosition";
    static constexpr const char* frontendUpdateSnippetEvent    = "frontendUpdateSnippetMeta";
    static constexpr const char* frontendSetSnippetColorEvent  = "frontendSetSnippetColor";
    // { id, favourite } — toggle the user favourite (star) flag.
    static constexpr const char* frontendSetSnippetFavouriteEvent = "frontendSetSnippetFavourite";
    // { id, gainDb } — non-destructive playback trim (-24..+24 dB).
    static constexpr const char* frontendSetSnippetGainEvent   = "frontendSetSnippetGain";
    // { id } — set the trim so the snippet peak lands at -1 dBFS.
    static constexpr const char* frontendNormalizeSnippetEvent = "frontendNormalizeSnippet";
    static constexpr const char* frontendDeleteSnippetEvent    = "frontendDeleteSnippet";
    static constexpr const char* frontendDetectSnippetKeyEvent = "frontendDetectSnippetKey";
    static constexpr const char* frontendSaveSnippetEvent      = "frontendSaveSnippet";
    static constexpr const char* frontendExportSnippetEvent    = "frontendExportSnippet";
    // Stems (0038): { enabled } toggles session stem capture; { source }
    // ("take" | "loop") exports the latest capture's stems.
    static constexpr const char* frontendSetCaptureStemsEvent  = "frontendSetCaptureStems";
    static constexpr const char* frontendExportStemsEvent      = "frontendExportStems";
    // Companion dry / DI capture (0069): { enabled } toggles persisted DI capture,
    // { enabled } toggles Wet/Dry take-review audition, and export actions write
    // the companion 24-bit DI file for a library snippet or song take.
    static constexpr const char* frontendSetSaveDryEvent       = "frontendSetSaveDry";
    static constexpr const char* frontendSetTakeReviewDryEvent = "frontendSetTakeReviewDry";
    static constexpr const char* frontendExportSnippetDryEvent = "frontendExportSnippetDry";
    static constexpr const char* frontendExportSongTakeDryEvent = "frontendExportSongTakeDry";
    // Import external audio (FileChooser) or dropped bytes (base64).
    static constexpr const char* frontendImportAudioEvent      = "frontendImportAudio";
    static constexpr const char* frontendImportAudioDataEvent  = "frontendImportAudioData";
    static constexpr const char* frontendSaveLoopEvent         = "frontendSaveLoop";
    // { id } — load a library snippet into the looper as the current loop,
    // resampled to the session rate (0056). Non-destructive; saving the
    // overdubbed loop makes a new "<source> overdub" snippet.
    static constexpr const char* frontendLoadSnippetIntoLooperEvent = "frontendLoadSnippetIntoLooper";
    static constexpr const char* frontendRevealSnippetEvent    = "frontendRevealSnippet";
    static constexpr const char* frontendChooseFolderEvent     = "frontendChooseLibraryFolder";
    static constexpr const char* frontendOpenFolderEvent       = "frontendOpenLibraryFolder";
    static constexpr const char* frontendRefreshLibraryEvent   = "frontendRefreshLibrary";
    // Diagnostics (0016): copy an audio-free support report to the
    // clipboard, or open the folder that holds crash-info.txt.
    static constexpr const char* frontendCopyDiagnosticsEvent  = "frontendCopyDiagnostics";
    static constexpr const char* frontendOpenDiagnosticsFolderEvent = "frontendOpenDiagnosticsFolder";
    // Fired by the React app once the WebView has loaded, so the
    // backend can push a fresh snippet snapshot. The processor's
    // restoreUserState loads snippets from disk before the editor
    // is constructed, so the corresponding libraryChanged listener
    // notification fires before any listener is registered and is
    // lost. The initial withInitialisationData blob can also race
    // the page being ready to read it, so we don't rely on it
    // either. Asking once on mount is the belt-and-suspenders fix
    // that mirrors what the chain UI already does.
    static constexpr const char* frontendGetSnippetsEvent      = "frontendGetSnippets";
    static constexpr const char* frontendRenameTagEvent        = "frontendRenameTag";
    // Named setlists (0035): { name } create, { id, name } rename,
    // { id } delete, { setlistId, id } add/remove a snippet,
    // { id, ids } replace the order.
    static constexpr const char* frontendCreateSetlistEvent    = "frontendCreateSetlist";
    static constexpr const char* frontendRenameSetlistEvent    = "frontendRenameSetlist";
    static constexpr const char* frontendDeleteSetlistEvent    = "frontendDeleteSetlist";
    static constexpr const char* frontendAddSnippetToSetlistEvent    = "frontendAddSnippetToSetlist";
    static constexpr const char* frontendRemoveSnippetFromSetlistEvent = "frontendRemoveSnippetFromSetlist";
    static constexpr const char* frontendSetSetlistOrderEvent  = "frontendSetSetlistOrder";
    // Bulk selection actions (0035): { ids, color } set one colour on many,
    // { ids } delete, { setlistId, ids } add to a setlist. One snapshot each.
    static constexpr const char* frontendSetSnippetsColorEvent = "frontendSetSnippetsColor";
    static constexpr const char* frontendDeleteSnippetsEvent   = "frontendDeleteSnippets";
    static constexpr const char* frontendAddSnippetsToSetlistEvent = "frontendAddSnippetsToSetlist";
    // Song builder (0065): { song } upserts a planning document, { id }
    // deletes one. The song array rides the snippets payload as `songs`.
    static constexpr const char* frontendSaveSongEvent         = "frontendSaveSong";
    static constexpr const char* frontendSaveSongNowEvent      = "frontendSaveSongNow";
    static constexpr const char* frontendDeleteSongEvent       = "frontendDeleteSong";
    // Song v2 (0068): { songId, sectionId } records a fixed-length section
    // take into the song folder; stop/cancel end it. Take/section actions are
    // explicit so a document save can never delete audio.
    static constexpr const char* frontendStartSongCaptureEvent = "frontendStartSongCapture";
    static constexpr const char* frontendStopSongCaptureEvent  = "frontendStopSongCapture";
    static constexpr const char* frontendCancelSongCaptureEvent= "frontendCancelSongCapture";
    static constexpr const char* frontendSetSongTakeActiveEvent= "frontendSetSongTakeActive";
    static constexpr const char* frontendDeleteSongTakeEvent   = "frontendDeleteSongTake";
    static constexpr const char* frontendImportSongTakeEvent   = "frontendImportSongTake";
    static constexpr const char* frontendDeleteSongSectionEvent= "frontendDeleteSongSection";
    static constexpr const char* frontendPlaySongEvent         = "frontendPlaySong";
    static constexpr const char* frontendStopSongEvent         = "frontendStopSong";
    static constexpr const char* frontendExportSongEvent       = "frontendExportSong";
    static constexpr const char* frontendOpenSongFolderEvent   = "frontendOpenSongFolder";
    static constexpr const char* frontendSetMetronomeEvent     = "frontendSetMetronome";
    static constexpr const char* frontendSetBpmEvent           = "frontendSetBpm";
    // { t } — a tap at a monotonic JS timestamp (ms). The backend averages
    // the last few taps and sets the BPM; ignored while a capture is active.
    static constexpr const char* frontendTapTempoEvent         = "frontendTapTempo";
    // Notated meter: { numerator, denominator } (e.g. { 6, 8 }).
    static constexpr const char* frontendSetTimeSignatureEvent  = "frontendSetTimeSignature";
    static constexpr const char* frontendSetCountInBeatsEvent  = "frontendSetCountInBeats";
    static constexpr const char* frontendSetDryLevelEvent      = "frontendSetDryLevel";
    static constexpr const char* frontendSetLoopLevelEvent     = "frontendSetLoopLevel";
    // { level } — overdub trim in dB (-60..0) applied to each new layer.
    static constexpr const char* frontendSetOverdubLevelEvent  = "frontendSetOverdubLevel";
    // Monitor/output soft-clip guard (0048): { enabled } turns it on, and
    // { ceilingDb } sets the dBFS ceiling (-12..0, default -1).
    static constexpr const char* frontendSetClipGuardEvent        = "frontendSetClipGuard";
    static constexpr const char* frontendSetClipGuardCeilingEvent = "frontendSetClipGuardCeiling";
    // { target } — clear a latched clip indicator ("input" | "record" |
    // "output" | "loop" | "all").
    static constexpr const char* frontendResetClipEvent         = "frontendResetClip";
    static constexpr const char* frontendSetClickParamsEvent   = "frontendSetClickParams";
    static constexpr const char* frontendSetClickLevelEvent    = "frontendSetClickLevel";
    // { outputOffset } — dedicated click output pair (0 = Out 1-2, 2 = Out 3-4, …).
    static constexpr const char* frontendSetClickOutputEvent   = "frontendSetClickOutput";
    // Click rhythm (0050): { subdivision } (0/2/3/4) and { accents: [bool…] }
    // (one per beat of the current meter) drive the metronome scheduling.
    static constexpr const char* frontendSetClickSubdivisionEvent = "frontendSetClickSubdivision";
    static constexpr const char* frontendSetClickAccentsEvent     = "frontendSetClickAccents";
    static constexpr const char* frontendSetMidiClockEvent     = "frontendSetMidiClock";
    static constexpr const char* frontendSetMidiClockOnRecordEvent = "frontendSetMidiClockOnRecord";
    static constexpr const char* frontendSetMidiDeviceEvent    = "frontendSetMidiDevice";
    static constexpr const char* frontendSetClickDuringCaptureEvent = "frontendSetClickDuringCapture";
    // Song rehearsal (0066): { enabled, startSample? } — start the click-only
    // transport at a sample offset (a song/section start plus the one-bar
    // count-in), or stop it.
    static constexpr const char* frontendSetPracticeRunningEvent = "frontendSetPracticeRunning";
    static constexpr const char* frontendSetLooperRecordingEvent = "frontendSetLooperRecording";
    static constexpr const char* frontendSetLooperPlayingEvent   = "frontendSetLooperPlaying";
    static constexpr const char* frontendSetLooperLoopingEvent   = "frontendSetLooperLooping";
    static constexpr const char* frontendSetLooperOverdubEvent   = "frontendSetLooperOverdub";
    // Session-only loop playback mode (0036): reverse direction and
    // tape-style half-speed. { enabled }
    static constexpr const char* frontendSetLoopReverseEvent   = "frontendSetLoopReverse";
    static constexpr const char* frontendSetLoopHalfSpeedEvent = "frontendSetLoopHalfSpeed";
    // Built-in tuner (0034): { enabled } opens/closes the popover (starts the
    // analysis worker), { pitch } sets the reference, { enabled } mutes the
    // monitor.
    static constexpr const char* frontendSetTunerOpenEvent           = "frontendSetTunerOpen";
    static constexpr const char* frontendSetTunerReferencePitchEvent = "frontendSetTunerReferencePitch";
    static constexpr const char* frontendSetTunerMonitorMuteEvent    = "frontendSetTunerMonitorMute";
    static constexpr const char* frontendSetLooperCountInEvent   = "frontendSetLooperCountIn";
    // Fixed capture length in bars (0 = Free, else 1/2/4/8).
    static constexpr const char* frontendSetLooperLengthBarsEvent = "frontendSetLooperLengthBars";
    static constexpr const char* frontendSetLoopCropEvent        = "frontendSetLoopCrop";
    static constexpr const char* frontendClearLoopEvent          = "frontendClearLoop";
    // Loop layer undo/redo (0030) — no payload.
    static constexpr const char* frontendLoopUndoEvent          = "frontendLoopUndo";
    static constexpr const char* frontendLoopRedoEvent          = "frontendLoopRedo";
    static constexpr const char* frontendAddVst3Event          = "frontendAddVst3";
    static constexpr const char* frontendRemoveVst3Event       = "frontendRemoveVst3";
    static constexpr const char* frontendMoveVst3Event         = "frontendMoveVst3";
    static constexpr const char* frontendSetVst3BypassEvent    = "frontendSetVst3Bypass";
    static constexpr const char* frontendSetVst3MidiPassEvent  = "frontendSetVst3MidiPass";
    static constexpr const char* frontendOpenVst3EditorEvent   = "frontendOpenVst3Editor";
    static constexpr const char* frontendCloseVst3EditorEvent  = "frontendCloseVst3Editor";
    static constexpr const char* frontendScanVst3FolderEvent   = "frontendScanVst3Folder";
    static constexpr const char* frontendGetVst3ChainEvent     = "frontendGetVst3Chain";
    static constexpr const char* frontendBlockVst3PluginEvent  = "frontendBlockVst3Plugin";
    static constexpr const char* frontendUnblockVst3PluginEvent = "frontendUnblockVst3Plugin";
    // { file } — clear a plugin-quarantine entry so the next restore/add can
    // retry it (Plugin manager, 0040).
    static constexpr const char* frontendClearPluginQuarantineEvent = "frontendClearPluginQuarantine";
    static constexpr const char* frontendAddChainEvent         = "frontendAddChain";
    static constexpr const char* frontendRemoveChainEvent      = "frontendRemoveChain";
    // { chain, delta } — delta is in chain positions (-1 earlier, +1 later).
    static constexpr const char* frontendMoveChainEvent        = "frontendMoveChain";
    static constexpr const char* frontendRenameChainEvent      = "frontendRenameChain";
    static constexpr const char* frontendSetChainInputsEvent   = "frontendSetChainInputs";
    static constexpr const char* frontendSetChainOutputEvent   = "frontendSetChainOutput";
    static constexpr const char* frontendSetChainRecordEvent   = "frontendSetChainRecord";
    static constexpr const char* frontendSetChainVolumeEvent   = "frontendSetChainVolume";
    static constexpr const char* frontendSetChainMuteEvent     = "frontendSetChainMute";
    // Monitor-only solo/mute: { chain, solo } / { chain, muted }.
    static constexpr const char* frontendSetChainMonitorSoloEvent = "frontendSetChainMonitorSolo";
    static constexpr const char* frontendSetChainMonitorMuteEvent = "frontendSetChainMonitorMute";
    static constexpr const char* frontendSetChainMidiChannelsEvent = "frontendSetChainMidiChannels";
    // { chain, device } — standalone per-MIDI-device routing; "" = All MIDI.
    static constexpr const char* frontendSetChainMidiInputDeviceEvent = "frontendSetChainMidiInputDevice";
    // { chain, color } — organisational colour key or "" to clear.
    static constexpr const char* frontendSetChainColorEvent = "frontendSetChainColor";
    // Named chain presets (0033): save { chain, name, overwrite }, load
    // { chain, file }, rename { file, name, overwrite }, delete { file }.
    static constexpr const char* frontendSaveChainPresetEvent   = "frontendSaveChainPreset";
    static constexpr const char* frontendLoadChainPresetEvent   = "frontendLoadChainPreset";
    static constexpr const char* frontendRenameChainPresetEvent = "frontendRenameChainPreset";
    static constexpr const char* frontendDeleteChainPresetEvent = "frontendDeleteChainPreset";
    // { dWidth } — device-pixel width delta from the WebUI's corner resize
    // grip (the window has no OS/host resize border). The editor applies
    // the locked aspect ratio + size limits and resizes its window.
    static constexpr const char* frontendResizeEditorEvent     = "frontendResizeEditor";
    // { enabled } — standalone-only maximise/restore (0060). The editor
    // grows the top-level window to the largest aspect-correct size that
    // fits the display work area, keeping the OS title bar.
    static constexpr const char* frontendSetMaximisedEvent     = "frontendSetMaximised";
    // Stage Mode & Live Rigs (0071).
    static constexpr const char* frontendGetLiveStateEvent         = "frontendGetLiveState";
    static constexpr const char* frontendLiveSelectSceneEvent      = "frontendLiveSelectScene";
    static constexpr const char* frontendLiveCaptureSceneEvent     = "frontendLiveCaptureScene";
    static constexpr const char* frontendLiveUpdateSceneEvent      = "frontendLiveUpdateScene";
    static constexpr const char* frontendLiveDeleteSceneEvent      = "frontendLiveDeleteScene";
    static constexpr const char* frontendLiveToggleStompboxEvent   = "frontendLiveToggleStompbox";
    static constexpr const char* frontendLiveSetStompboxEvent      = "frontendLiveSetStompbox";
    static constexpr const char* frontendLiveClearStompboxEvent    = "frontendLiveClearStompbox";
    static constexpr const char* frontendLiveSaveRigEvent          = "frontendLiveSaveRig";
    static constexpr const char* frontendLiveUpdateRigMetaEvent    = "frontendLiveUpdateRigMeta";
    static constexpr const char* frontendLiveLoadRigEvent          = "frontendLiveLoadRig";
    static constexpr const char* frontendLiveDeleteRigEvent        = "frontendLiveDeleteRig";
    static constexpr const char* frontendLiveMidiLearnStartEvent   = "frontendLiveMidiLearnStart";
    static constexpr const char* frontendLiveMidiLearnCancelEvent  = "frontendLiveMidiLearnCancel";
    static constexpr const char* frontendLiveMidiClearBindingEvent = "frontendLiveMidiClearBinding";
    static constexpr const char* frontendLiveNavigateEvent         = "frontendLiveNavigate";
    static constexpr const char* frontendLiveSelectSongEvent       = "frontendLiveSelectSong";
    // Jam Mode (0074).
    static constexpr const char* frontendGetJamStateEvent          = "frontendGetJamState";
    static constexpr const char* frontendJamSetRunningEvent        = "frontendJamSetRunning";
    static constexpr const char* frontendJamQueuePatternEvent      = "frontendJamQueuePattern";
    static constexpr const char* frontendJamSetPatternChainEvent   = "frontendJamSetPatternChain";
    static constexpr const char* frontendJamToggleStepEvent        = "frontendJamToggleStep";
    static constexpr const char* frontendJamSetStepEvent           = "frontendJamSetStep";
    static constexpr const char* frontendJamSetPatternLengthEvent  = "frontendJamSetPatternLength";
    static constexpr const char* frontendJamClearPatternEvent      = "frontendJamClearPattern";
    static constexpr const char* frontendJamGeneratePatternEvent   = "frontendJamGeneratePattern";
    static constexpr const char* frontendJamSetLaneConfigEvent     = "frontendJamSetLaneConfig";
    static constexpr const char* frontendJamSetLaneMutedEvent      = "frontendJamSetLaneMuted";
    static constexpr const char* frontendJamPreviewNoteEvent       = "frontendJamPreviewNote";
    static constexpr const char* frontendJamAddLaneEvent           = "frontendJamAddLane";
    static constexpr const char* frontendJamRemoveLaneEvent        = "frontendJamRemoveLane";
    static constexpr const char* frontendJamTogglePolyNoteEvent    = "frontendJamTogglePolyNote";
    static constexpr const char* frontendJamSetPolyNoteEvent       = "frontendJamSetPolyNote";
    static constexpr const char* frontendJamSetRecordLaneEvent     = "frontendJamSetRecordLane";
    static constexpr const char* frontendJamLoopRecordEvent        = "frontendJamLoopRecord";
    static constexpr const char* frontendJamLoopPlayToggleEvent    = "frontendJamLoopPlayToggle";
    static constexpr const char* frontendJamLoopSetBarsEvent       = "frontendJamLoopSetBars";
    static constexpr const char* frontendJamLoopSetMutedEvent      = "frontendJamLoopSetMuted";
    static constexpr const char* frontendJamLoopSetGainDbEvent     = "frontendJamLoopSetGainDb";
    static constexpr const char* frontendJamLoopClearEvent         = "frontendJamLoopClear";
    static constexpr const char* frontendJamLoopSetNameEvent       = "frontendJamLoopSetName";
    static constexpr const char* frontendJamSaveSetEvent           = "frontendJamSaveSet";
    static constexpr const char* frontendJamUpdateSetMetaEvent     = "frontendJamUpdateSetMeta";
    static constexpr const char* frontendJamLoadSetEvent           = "frontendJamLoadSet";
    static constexpr const char* frontendJamDeleteSetEvent         = "frontendJamDeleteSet";
    static constexpr const char* frontendJamBounceToLibraryEvent   = "frontendJamBounceToLibrary";
    static constexpr const char* frontendJamExportStemsEvent       = "frontendJamExportStems";
    static constexpr const char* frontendJamTransposePatternEvent  = "frontendJamTransposePattern";
    static constexpr const char* frontendJamCopyBarEvent           = "frontendJamCopyBar";

    static constexpr const char* backendVst3ChainEvent        = "backendVst3Chain";
    static constexpr const char* backendVst3ScanProgressEvent = "backendVst3ScanProgress";
    static constexpr const char* backendVst3LoadFailedEvent   = "backendVst3LoadFailed";
    static constexpr const char* backendLiveStateEvent        = "backendLiveState";
    static constexpr const char* backendJamStateEvent         = "backendJamState";

    static constexpr const char* backendParametersEvent = "backendParameters";
    static constexpr const char* backendSnippetsEvent   = "backendSnippets";
    static constexpr const char* backendTransportEvent  = "backendTransport";
    static constexpr const char* backendNotifyEvent     = "backendNotify";

    // File-chooser / dialog handlers — public so the event-listener lambdas
    // registered inside makeWebViewOptions can call them.
    void handleSaveSnippet(const juce::var& data);
    void handleExportSnippet(const juce::var& data);
    void handleExportSnippetDry(const juce::var& data);
    void handleExportSongTakeDry(const juce::var& data);
    void handleExportStems(const juce::var& data);
    void handleExportJamStems();
    void handleImportAudio();
    void handleImportAudioData(const juce::var& data);
    void handleSaveLoop();
    void handleExportSong(const juce::String& songId);
    void handleRevealSnippet(const juce::var& data);
    void handleChooseLibraryFolder();
    void handleOpenLibraryFolder();
    void handleCopyDiagnostics();
    void handleOpenDiagnosticsFolder();

    // VST3 chain handlers — public so the listener lambdas can drive them.
    // The "chain" argument is a stable chain id (e.g. "chain0") that the
    // processor resolves to a PluginChain; index is the slot index within
    // that chain.
    void openVst3Editor (const juce::String& chain, int slotIndex);
    void closeVst3Editor (const juce::String& chain, int slotIndex, bool deleteAfterClose);
    void closeAllVst3Editors();
    void emitVst3ChainSnapshot();
    // Chain lifecycle handlers. The processor owns the chain objects;
    // these wrappers add/remove/rename and then refresh the editor's
    // per-chain window bindings and the UI snapshot.
    void handleAddChain (const juce::var& data);
    void handleRemoveChain (const juce::var& data);
    void handleMoveChain (const juce::var& data);
    void handleRenameChain (const juce::var& data);
    void handleSetChainInputs (const juce::var& data);
    void handleSetChainOutput (const juce::var& data);
    void handleSetChainRecord (const juce::var& data);
    void handleSetChainVolume (const juce::var& data);
    void handleSetChainMute (const juce::var& data);
    void handleSetChainMonitorSolo (const juce::var& data);
    void handleSetChainMonitorMute (const juce::var& data);
    // { dWidth } — resize the editor by a device-pixel width delta from
    // the WebUI corner grip, preserving the locked aspect ratio.
    void handleResizeEditor (const juce::var& data);
    // { enabled } — standalone maximise/restore (0060).
    void handleSetMaximised (const juce::var& data);
    void handleSetChainMidiChannels (const juce::var& data);
    void handleSetChainMidiInputDevice (const juce::var& data);
    void handleSetChainColor (const juce::var& data);
    // Named chain presets (0033).
    void handleSaveChainPreset (const juce::var& data);
    void handleLoadChainPreset (const juce::var& data);
    void handleRenameChainPreset (const juce::var& data);
    void handleDeleteChainPreset (const juce::var& data);
    // (Re)wire the per-chain onSlotRemoved callbacks and drop editor
    // windows for chains that no longer exist. Called after the chain
    // list changes so a removed slot/chain always closes its windows.
    void refreshChainEditorBindings();
    // Id of the first chain, used as the fallback when a chain event
    // arrives without a "chain" field (empty when no chains exist).
    juce::String defaultChainId() const;
    // Push a fresh snippet + library-folder snapshot to the
    // WebView. The frontendGetSnippetsEvent listener inside
    // makeWebViewOptions calls this when React asks for a fresh
    // copy on mount, so it has to be public like the other
    // emit*Snapshot methods.
    void emitLibraryToFrontend();
    void emitLiveStateToFrontend();
    void emitJamStateToFrontend();
    // Rebuild the vst3EditorWindows maps so the windows are keyed by
    // their plugin's current slot index. Called after a reorder so
    // windows that survived the move stay attached to the right slot
    // (the underlying plugin instance is unchanged — only the index
    // shifted). Matches by the stored plugin pointer, and the window's
    // close callback resolves its current key at close time.
    void rekeyVst3EditorWindows();
    void scanVst3Folder (const juce::File& folder);
    void scanDefaultVst3Folder();
    void pickVst3FileAndAdd (const juce::String& chain);
    void addVst3FromPath (const juce::String& chain, const juce::File& vst3File,
                          const juce::String& pluginId = {});

    // Snapshot helpers — public so the listener lambdas can use them.
    juce::var makeSnippetsSnapshot() const;
    juce::var makeTagNamesSnapshot() const;
    juce::var makeSetlistsSnapshot() const;
    juce::var makeSongsSnapshot() const;
    juce::var makeTransportSnapshot() const;

    // Fire a transient notification to the frontend. Public so the
    // event-listener lambdas outside the class can push error /
    // success messages after operations like save / persist.
    void sendNotification(const juce::String& message, const juce::String& level);

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void handleAsyncUpdate() override;
    void timerCallback() override;

    // BluePrinterAudioProcessor::Listener
    void libraryChanged() override;
    void transportChanged() override;
    void pluginChainChanged() override;
    void liveStateChanged() override;
    void jamStateChanged() override;

    juce::String resolveWebUiUrl() const;
    juce::File getWebUiDistRoot() const;
    void emitParameterSnapshotToFrontend();
    void emitTransportToFrontend();
    juce::var makeParameterSnapshot() const;

    // Drives the next file of an in-flight VST3 scan. Called from
    // timerCallback on the message thread.
    void runScanStep();
    void emitScanProgress (bool active, int current, int total, const juce::String& currentFile);

    void saveSnippetWithDialog(int snippetId, const juce::File& startingFolder);
    void exportSnippetWithDialog(int snippetId, const juce::File& startingFolder);
    void exportStemsWithDialog(const juce::String& source, const juce::File& startingFile);
    void pickLibraryFolder(const juce::File& startingFolder);
    void pickLibraryFolderThenSave(int pendingSnippetId);

    BluePrinterAudioProcessor& audioProcessor;

    // Standalone-window maximise (0060/0061). Declared before webView because
    // makeTransportSnapshot() runs during webView's construction and reads
    // `maximised` for the initial transport blob. Message thread only.
    void setWindowMaximised (bool shouldBeMaximised);
    // Normal (aspect-locked) vs fill-screen (any aspect) size constraints.
    void applyEditorSizeLimits();
    void relaxEditorSizeLimits();
    bool maximised = false;
    int preMaximiseEditorWidth = 0;
    int preMaximiseEditorHeight = 0;
    juce::Point<int> preMaximiseWindowPosition;
    bool applyingWindowLayout = false;

    juce::Label fallbackLabel;

    // Native startup splash. The WebView stays hidden until its page has
    // loaded (or a fallback timeout elapses), so the WebView2 cold-start
    // gap paints branded paper instead of a blank window. `webViewRequested`
    // is only set once a navigation has been kicked off — the fallback
    // label path never shows the splash.
    void revealWebView();
    void drawStartupSplash (juce::Graphics&);
    void enterSplashWindowMode();
    void exitSplashWindowMode();
    void layoutTitleBarMaximiseButton();
    bool webViewRequested = false;
    bool webViewRevealed  = false;
    int64_t webViewRevealDeadline = 0;
    float splashPhase = 0.0f;

    // Standalone borderless startup splash popup: while booting / restoring
    // plugins in standalone mode, collapse the JUCE DocumentWindow title bar
    // via setTitleBarHeight(0) (never calling setUsingNativeTitleBar,
    // setResizable, or setTitleBarButtonsRequired — all three trigger
    // recreateDesktopWindow() and destroy the Win32 HWND, orphaning WebView2).
    bool splashWindowArmed = false;
    bool splashWindowMode  = false;
    int savedTitleBarHeight = 26;
    int splashRestoreWidth  = designWidth;
    int splashRestoreHeight = designHeight;
    int64_t splashWindowMinExitMs = 0;
    // Title-bar Maximise button added directly to the Standalone DocumentWindow
    // without calling setTitleBarButtonsRequired() (which recreates the HWND).
    std::unique_ptr<juce::Button> titleBarMaximiseButton;

    // Per-slot native VST3 editor windows, keyed by chain id and then
    // by slot index. The unique_ptr owns the DialogWindow, which in
    // turn owns the AudioProcessorEditor. The actual stored type is
    // the Vst3EditorWindow subclass declared in WebViewEditor.cpp; we
    // keep the map's pointer type as DialogWindow because the
    // subclass lives in an anonymous namespace and can't be named in
    // this header.
    std::map<juce::String, std::map<int, std::unique_ptr<juce::DialogWindow>>> editorWindows;

    std::atomic<bool> parameterUpdatePending { false };
    std::atomic<bool> libraryUpdatePending   { false };
    std::atomic<bool> transportUpdatePending { false };
    std::atomic<bool> chainUpdatePending     { false };
    std::atomic<bool> liveStateUpdatePending { false };
    std::atomic<bool> jamStateUpdatePending  { false };

    // Debounced editor-size persist. Dragging the window corner fires
    // many resized() calls; the properties-file write runs from
    // timerCallback once resizing has settled. Message thread only.
    int  pendingEditorWidth  = 0;
    int  pendingEditorHeight = 0;
    bool editorSizePersistPending = false;
    int64_t editorSizePersistDeadline = 0;
    void flushEditorSizePersist();

    // Last reported input-bus width. The audio device can reconfigure the
    // bus at runtime (standalone Audio/MIDI Settings), which changes
    // getTotalNumInputChannels() without any chain mutation — so the 30 Hz
    // timer polls it and re-emits the chain snapshot when it moves, keeping
    // the per-chain input chips in sync. Message thread only.
    int lastInputChannels = 0;
    int lastOutputChannels = 0;

    // Held by the FileChooser callbacks. Reset once the dialog closes.
    std::unique_ptr<juce::FileChooser> activeFileChooser;

    // In-flight VST3 scan. Lives on the message thread and is driven one
    // file at a time from timerCallback() so per-file progress is visible
    // without blocking the message loop. The per-file describe runs on a
    // worker thread (see Vst3Library::describeVst3FileAsync) so a
    // misbehaving .vst3 — modal license dialog, hung initialize(),
    // throwing factory call — can be timed out and skipped without
    // bringing the message thread (and the whole UI) down.
    struct Vst3ScanState
    {
        juce::File folder;
        juce::Array<juce::File> files;
        int currentIndex = 0;
        juce::Array<juce::var> pluginArray;
        // True between the kick-off of an async describe and its
        // completion callback. runScanStep uses this to avoid stacking
        // multiple per-file workers.
        bool asyncScanInFlight = false;
    };
    std::unique_ptr<Vst3ScanState> activeScan;

    // Lifetime guard for async scan callbacks. The DescribeWaiter
    // posted by describeVst3FileAsync captures a weak_ptr to aliveToken
    // and bails out if the editor has been destroyed (or the token
    // explicitly reset) before the worker finishes. Set in the
    // destructor before other members are torn down so any in-flight
    // callback that fires after the destructor returns is a no-op.
    std::shared_ptr<int> aliveToken = std::make_shared<int> (0);
    std::atomic<bool> disposed { false };

    // Declared last on purpose: members are destroyed in reverse declaration
    // order, so this component (and its listeners, which capture raw `owner`
    // pointers) is torn down first, while everything it can still reach —
    // editor windows, the active FileChooser, the scan state and the alive
    // token — is still alive.
    BluePrinterWebViewComponent webView;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BluePrinterWebViewEditor)
};
