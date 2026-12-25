---
id: "0073"
title: "Jam Mode Phase 1: 4-Lane Step Sequencer and 4-Lane Clock-Synced Looper Core"
status: in-progress
blocked_by: []
---

# Jam Mode Phase 1: 4-Lane Step Sequencer and 4-Lane Clock-Synced Looper Core

## Problem

Performing live techno / groovebox sets with hardware MIDI drum machines, hardware synths,
hosted VST3 instruments, and guitar/bass requires two real-time-safe, pure-logic DSP/MIDI
engines that lock sample-accurately to BluePrinter's master clock:

1. A **4-lane 16-step MIDI sequencer** (`StepSequencer`) supporting 1–4 bar pages (16–64 steps),
   A/B/C/D pattern banks, Drum-trigger and Melodic-note modes (per-step pitch + velocity/accent),
   1-click techno pattern generators (4/4 kick, offbeat hats, rolling 16th bass, Euclidean), and
   JSON persistence — capable of targeting either a hosted VST3 chain or an external MIDI output
   channel (1–16).
2. A **4-lane clock-synced audio looper** (`MultiTrackLooper`) for layering guitar, bass, and
   textures over the running clock with next-bar quantized Rec/Play/Overdub transitions,
   independent instant Mute/Clear, and fixed bar-length capture (1/2/4/8/16 bars).

## Required change

1. **`Source/StepSequencer.h/.cpp`:**
   - 4 assignable lanes (`maxLanes = 4`), 4 pattern slots per lane (`A/B/C/D`, `maxPatterns = 4`),
     up to 64 steps per pattern (`16`, `32`, `48`, or `64` steps = 1–4 bars of 16th notes).
   - Per-step data: `active` (bool), `note` (0..127, default drum/bass note), `velocity` (1..127),
     `accent` (bool, boosts velocity), `gateFraction` (0.1..0.95).
   - Per-lane routing: `name`, `mode` (`Drum` | `Melodic`), `targetKind` (`Chain` | `MidiOut`),
     `targetChainId`, `midiChannel` (1..16), `muted` (bool).
   - Sample-accurate `advanceBlock(samplePos, numSamples, sampleRate, bpm, onNoteEvent)` emitting
     sample-offset Note-On and Note-Off events with zero allocations and zero blocking locks.
   - Next-bar quantized pattern switching (`queuePattern(patternIndex)` fires at step 0 of the
     next bar).
   - Built-in 1-click techno generators (`fillFourOnFloor`, `fillOffbeatHats`, `fillRollingBass`,
     `fillEuclidean(pulses, steps, rotation)`).
   - JSON `toVar()` / `fromVar()` persistence.
2. **`Source/MultiTrackLooper.h/.cpp`:**
   - 4 independent loop lanes (`maxLanes = 4`, e.g., Bass, Guitar, Lead, Texture), preallocated
     in `prepare(sampleRate, maxSecondsPerLane)` so `processBlock` never allocates.
   - Per-lane state: `Empty | ArmedRec | Recording | Playing | Overdubbing | Stopped`,
     `lengthBars` (1/2/4/8/16), `muted` (instant with ~5 ms click-free gain ramp), `gainDb`.
   - Next-bar quantization driven by master bar-boundary sample offset: arming Rec starts on the
     next bar downbeat and auto-transitions to `Playing` after `lengthBars` bars; arming Play/Stop
     or Overdub snaps cleanly to the next bar boundary.
   - Renders summed stereo output of all active non-muted lanes and exposes per-lane peaks/state
     for UI metering and bounce-to-library export.
3. **Unit tests (`Tests/test_StepSequencer.cpp`, `Tests/test_MultiTrackLooper.cpp`):**
   - Sample-accurate 16th-note firing, Note-Off gate timing, next-bar pattern quantization,
     techno generators (4/4, offbeat, rolling bass, Euclidean), JSON round-trip.
   - Multi-lane next-bar quantized record/play/overdub, independent mute/clear, sum mix, and
     length clamping.

## Acceptance criteria

- `BluePrinterTests` compiles and passes all new `StepSequencer` and `MultiTrackLooper` tests.
- Zero allocations and zero blocking locks on all audio-thread paths.
