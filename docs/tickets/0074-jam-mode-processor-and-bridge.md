---
id: "0074"
title: "Jam Mode Phase 2: Processor Integration, Outbound MIDI Notes, MIDI Learn & Jam Set Store"
status: ready-for-agent
blocked_by: ["0073"]
---

# Jam Mode Phase 2: Processor Integration, Outbound MIDI Notes, MIDI Learn & Jam Set Store

## Problem

Wire `StepSequencer` and `MultiTrackLooper` into `BluePrinterAudioProcessor`, `MidiSendQueue` /
`MidiClockOutput`, `MidiControllerMap`, `WebViewEditor`, and `bridge.js` so Jam Mode drives real
VST3 chains, external MIDI hardware, and synced guitar/bass audio loops.

## Required change

1. **Outbound MIDI Note-On/Note-Off queue (`Source/MidiSendQueue.h` & `MidiClockOutput.cpp`):**
   - Add a lock-free note ring buffer alongside clock pulses/Program Change so sequencer lanes
     targeting `MidiOut` send tight Note-On/Note-Off messages to external hardware synths/drum
     machines on channels 1–16.
2. **Processor orchestration (`Source/PluginProcessor.h/.cpp`):**
   - Own `StepSequencer` and `MultiTrackLooper`, synchronized to the same master clock phase as
     `MidiClockOutput` and `MetronomePlayer`.
   - Route sequencer `Chain`-targeted notes into the matching `PluginChain`'s `midiForChain`
     buffer (respecting chain MIDI channel filter) and `MidiOut`-targeted notes into
     `MidiClockOutput`.
   - Feed `recordingMixBuffer` into `MultiTrackLooper` for guitar/bass capture and mix loop lane
     playback into the monitor bus (and optional Bounce-to-Library capture).
   - Extend `MidiControllerMap` actions for hands-free Jam control: `jam:clock`,
     `jam:loop:0..3`, `jam:pattern:0..3`, `jam:chainMute:0..7`.
   - Persist named **Jam Sets** (BPM, patterns A–D, lane routing) under
     `%APPDATA%/Retrokielto/jam-sets/`.
3. **Bridge events (`WebViewEditor.h/.cpp` & `WebUI/src/bridge.js`):**
   - `frontendJam*` events for clock start/stop, step toggles, lane config, pattern select,
     techno generators, loop lane Rec/Play/Mute/Clear, Jam Set save/load/delete, and Bounce to
     Library; dedicated `backendJamState` snapshot.

## Acceptance criteria

- `BridgeEventParity` and `BluePrinterTests` pass.
- Master MIDI clock, VST3 sequencer lanes, external MIDI notes, and 4 audio loop lanes stay
  sample-locked with zero drift.
