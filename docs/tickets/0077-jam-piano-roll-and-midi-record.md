---
id: "0077"
title: "Jam Mode: Polyphonic Inline Piano Roll and Live MIDI Keyboard Overdub Recording"
status: done
blocked_by: ["0075"]
---

# Jam Mode: Polyphonic Inline Piano Roll and Live MIDI Keyboard Overdub Recording

## Problem

Programming complex melodies or chords on a monophonic 16-step row is slow when the player has a
MIDI keyboard connected.

## Solution implemented

1. **Polyphonic multi-step notes in `StepSequencer` (`Source/StepSequencer.h/.cpp`):**
   - Each pattern carries up to `128` polyphonic `PolyNote` slots (`step`, `note`, `lengthSteps`,
     `velocity`), tracked by a 64-voice audio-thread `activeNotes` pool (zero allocations/locks)
     so chords and multi-step held notes receive exact sample-accurate Note-Offs.
   - Persisted alongside `steps` in `toVar()` / `fromVar()`.
2. **Live MIDI keyboard overdub recording (`captureLiveMidi` / `drainRecordedNotes`):**
   - Per-lane `recordArmedLane` atomic (`frontendJamSetRecordLane`).
   - While Jam is running, incoming MIDI keyboard Note-On/Note-Off events quantize to the nearest
     16th step, preserve held `lengthSteps`, push onto a lock-free 64-slot SPSC ring, and commit
     on the message thread in `timerCallback`.
3. **Inline 2-Octave Piano Roll (`WebUI/src/components/JamMode.jsx` & `styles.css`):**
   - Toggle via `Roll` on any sequencer row; `● Rec` arms live MIDI keyboard overdub.
   - Features 24 clickable audition keys, Octave `−/+`, Note Length brush (`1/2/4/8` steps),
     16-step grid for the active bar page, and live playhead tracking.
