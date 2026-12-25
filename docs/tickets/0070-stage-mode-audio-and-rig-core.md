---
id: "0070"
title: "Stage Mode Phase 1: Audio spillover, MIDI controller map, outbound PC and LiveRig store"
status: in-progress
blocked_by: []
---

# Stage Mode Phase 1: Audio spillover, MIDI controller map, outbound PC and LiveRig store

## Problem

Performing live with parallel VST3 guitar and synth chains plus a hardware drum machine requires:
1. Glitch-free, tail-preserving chain switching (no plugin reloads mid-song).
2. Universal MIDI footswitch Learn (CC, Program Change, Note-On) with channel capture and message consumption so pedals never trigger synth chains.
3. Outbound MIDI Program Change support to switch hardware drum machine patterns on scene change.
4. A clean, unit-tested data model and persistence layer for **Live Rigs** (multi-chain bundles + up to 8 Scenes + Stompbox definitions).

## Required change

1. **`Source/PluginChain.h/.cpp` — Smooth input-mute ("Trails / Spillover"):**
   - Add per-chain `inputMuted` atomic (default `false`) with a ~5 ms linear gain ramp applied to the chain's input buffer before running slots, so disabling a chain in a Scene lets delay/reverb tails decay naturally.
   - Add a `pendingAllNotesOff` atomic so disarming a MIDI chain injects CC 123 (All Notes Off) across active channels on the next block so held keyboard notes never stick.
2. **`Source/MidiSendQueue.h` & `Source/MidiClockOutput.h/.cpp` — Outbound Program Change:**
   - Add a lock-free Program Change slot/queue (`sendProgramChange(int channel, int program)`) drained by the existing `MidiClockOutput` sender thread (zero locks/allocations on the audio thread).
3. **`Source/MidiControllerMap.h/.cpp` — Universal MIDI Learn + Auto-Consume (pure logic):**
   - Represents learned bindings: `{ actionId, messageType (CC | PC | NoteOn), channel (1..16), number (0..127), momentary (bool) }`.
   - Actions: `scene:0`..`scene:7`, `scene:prev`, `scene:next`, `song:prev`, `song:next`, `stomp:0`..`stomp:7`.
   - `processMidiBuffer(MidiBuffer&, TriggerCallback)` matches incoming messages, enforces CC threshold (`>= 64` rising edge for momentary, toggle on change for latching), invokes callbacks, and strips matched messages from the buffer so synth chains never hear footswitch traffic.
   - JSON serialisation/deserialisation + Learn capture helper.
4. **`Source/LiveRig.h/.cpp` — Live Rig / Scene / Stompbox model & store:**
   - `LiveScene`: name, per-chain overrides (`chainId -> { inputMuted, hardMuted, volumeDb, wantsMidi, slotBypasses }`), optional `bpm` (`<= 0` = keep current), `clockAction` (`keep | start | stop`), optional `drumPcChannel` (1..16) + `drumPcProgram` (0..127, `-1` = none).
   - `LiveStompbox`: label, target (`chainInput | chainMute | slotBypass`), `chainId`, `slotIndex`.
   - `LiveRig`: version, id, name, chains bundle (reusing `ChainStatePersistence` JSON), scenes (up to 8), stompboxes (up to 8).
   - Folder store under `%APPDATA%/Retrokielto/live-rigs/` with safe filenames, atomic `TemporaryFile` writes, list/load/save/delete.
5. **Unit tests (`Tests/`):**
   - `Tests/test_MidiControllerMap.cpp`: CC momentary/latching, PC, Note-On, channel filtering, auto-consume stripping, JSON round-trip.
   - `Tests/test_LiveRig.cpp`: Scene/Stompbox/Rig sanitisation, JSON round-trip, folder store save/load/delete, safe path rejection.
   - Extend `Tests/test_MidiSendQueue.cpp` for Program Change lock-free queueing.

## Acceptance criteria

- All new pure-logic modules compile into `BluePrinterTests` and pass `ctest`.
- Audio-thread paths (`inputMuted` ramp, `MidiControllerMap` matching/stripping, `sendProgramChange`) perform zero allocations and zero blocking locks.
