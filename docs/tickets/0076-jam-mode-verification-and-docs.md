---
id: "0076"
title: "Jam Mode Phase 4: Hardware Smoke Test, Bounce Stems & Documentation"
status: ready-for-agent
blocked_by: ["0075"]
---

# Jam Mode Phase 4: Hardware Smoke Test, Bounce Stems & Documentation

## Problem

Verify end-to-end Jam Mode stability with real hardware MIDI drum machines, hardware synths,
hosted VST3 plugins, and guitar/bass looping, and document the complete Jam Mode workflow.

## Required change

1. Manual Windows/macOS smoke test:
   - External drum machine synced via MIDI Clock + Program Change + audio return on an FX Chain.
   - VST3 synth driven by `StepSequencer` lane + live guitar/bass looped across 2+ `MultiTrackLooper`
     lanes with footswitch MIDI Learn.
   - Bounce live jam to Snippet Library and verify WAV + sidecar reload.
2. Update `CONTEXT.md`, `docs/architecture/audio-path.md`, and `docs/architecture/webui.md`.
