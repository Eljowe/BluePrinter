---
id: "0071"
title: "Stage Mode Phase 2: Processor live-rig orchestration, MIDI Learn and bridge events"
status: in-progress
blocked_by: ["0070"]
---

# Stage Mode Phase 2: Processor live-rig orchestration, MIDI Learn and bridge events

## Problem

Wire the Phase 1 core modules (`MidiControllerMap`, `LiveRig`, `PluginChain` input-mute spillover + All-Notes-Off, outbound Program Change) into `BluePrinterAudioProcessor`, `SongStore`, `WebViewEditor`, and `bridge.js`.

## Required change

1. **`Source/SongStore.h/.cpp` & `WebUI/src/songModel.js`:**
   - Add optional `liveRigId` and `defaultSceneIndex` fields on `Song` (sanitised, persisted, backwards-compatible).
2. **`Source/PluginProcessor.h/.cpp`:**
   - Own `MidiControllerMap` (persisted in `PropertiesFile`), active `LiveRig` state (`activeRigId`, `activeSceneIndex`, `liveScenes`, `liveStompboxes`), and MIDI Learn state (`midiLearnAction`).
   - In `processBlock`: run `MidiControllerMap` against incoming MIDI before chains see it (auto-consuming matched footswitch messages and queueing triggered actions lock-free to the message thread / applying audio-safe chain toggles immediately).
   - Apply Scene: updates chain `inputMuted` (spillover), optional `hardMuted`, volume trim, slot bypasses, `wantsMidi` (triggering All-Notes-Off on newly disarmed chains), optional BPM, MIDI Clock Start/Stop, and outbound MIDI Program Change to the drum machine.
   - Apply Stompbox toggle: flips chain input-mute, chain hard-mute, or slot bypass on top of the active scene.
   - Rig save/load/delete: saves current chains + scenes + stompboxes as a named Rig; loading a Rig applies its chains through the existing deferred restore engine and installs its scenes/stompboxes.
   - Prev/Next Scene and Prev/Next Song (or Rig) navigation.
3. **`Source/WebViewEditor.h/.cpp` & `WebUI/src/bridge.js`:**
   - Add bridge events (verified by `BridgeEventParity`):
     - `frontendLiveSelectScene` `{ index }`
     - `frontendLiveCaptureScene` `{ index, name?, bpm?, clockAction?, drumPcChannel?, drumPcProgram? }`
     - `frontendLiveUpdateScene` `{ index, name?, bpm?, clockAction?, drumPcChannel?, drumPcProgram? }`
     - `frontendLiveDeleteScene` `{ index }`
     - `frontendLiveToggleStompbox` `{ index }`
     - `frontendLiveSetStompbox` `{ index, label, target, chainId, slotIndex }`
     - `frontendLiveClearStompbox` `{ index }`
     - `frontendLiveSaveRig` `{ name, id? }`
     - `frontendLiveLoadRig` `{ id }`
     - `frontendLiveDeleteRig` `{ id }`
     - `frontendLiveMidiLearnStart` `{ action }`
     - `frontendLiveMidiLearnCancel` `{}`
     - `frontendLiveMidiClearBinding` `{ action }`
     - `frontendLiveNavigate` `{ target, delta }` (`target`: `"scene" | "song"`)
   - Ship `liveState` snapshot in `backendLiveState` (or on `backendSnippets` / `backendTransport` as appropriate — dedicated `backendLiveState` keeps the 30 Hz transport payload lean!).

## Acceptance criteria

- `BridgeEventParity` and `BluePrinterTests` pass.
- Switching scenes never blocks or allocates on the audio thread and sends All-Notes-Off on disarmed MIDI chains.
- Matched footswitch MIDI messages never reach synth chains.
