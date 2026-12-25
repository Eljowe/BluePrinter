---
id: "0075"
title: "Jam Mode Phase 3: Studio | Jam | Stage Workspace UI"
status: ready-for-agent
blocked_by: ["0074"]
---

# Jam Mode Phase 3: Studio | Jam | Stage Workspace UI

## Problem

Provide a fast, tactile, Hallmark-styled **Jam** workspace (`Studio | Jam | Stage` in the
top-left mode switcher) where a performer can run the master MIDI clock, mute/unmute hardware and
VST3 instrument strips, program 16-step techno beats, and loop guitar/bass hands-free.

## Required change

1. **Top-left 3-mode switcher (`App.jsx`):** `Studio | Jam | Stage` using the existing
   `.workspace-mode-switch` square hairline component.
2. **`WebUI/src/components/JamMode.jsx` + Hallmark styles in `WebUI/src/styles.css`:**
   - **Master Clock Bar:** Start/Stop, BPM + Tap, live bar/beat/16th LED strip, MIDI Out device
     status, Bounce to Library, Tuner, Theme toggle.
   - **01 · Instrument Strips (unified with FX Chains):** Live performance cards for every FX
     Chain with instant Mute / Trails, Volume fader, MIDI/Seq indicator, and live meter.
   - **02 · 4-Lane 16-Step Sequencer:** Pattern A/B/C/D selector (blinking when queued for next
     bar), 16-step grid (with 1–4 bar page tabs), Drum/Melodic pitch editor, target picker (VST3
     Chain or MIDI Out Ch 1–16), and 1-click techno starters (4/4 Kick, Offbeat Hat, Rolling Bass,
     Euclidean).
   - **03 · 4-Lane Synced Looper:** 4 tactile loop pads (e.g., Bass, Guitar, Lead, Texture) with
     bar-length selector (1/2/4/8), queued-rec blinking state, instant Mute, Clear, and MIDI Learn
     badges.
   - **04 · Jam Sets drawer:** Save/load/delete Jam Sets cleanly.

## Acceptance criteria

- Follows BluePrinter's Hallmark studio-equipment language (`0px` square geometry, ink hairlines,
  warm paper / dark-studio tokens, cobalt live states, zero soft glows).
- `npm run build` and `BridgeEventParity` pass cleanly.
