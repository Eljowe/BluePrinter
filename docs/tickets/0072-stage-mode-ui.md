---
id: "0072"
title: "Stage Mode Phase 3: Full-screen Stage Mode UI (Perform / Edit)"
status: in-progress
blocked_by: ["0071"]
---

# Stage Mode Phase 3: Full-screen Stage Mode UI (Perform / Edit)

## Problem

Provide a distraction-free, stage-readable performance surface toggled from the header that follows BluePrinter's design language while staying safe and legible from 2 meters away.

## Required change

1. **Header toggle (`App.jsx`):** Add a **Stage Mode** button in the header bar that switches the workspace into full-screen Stage Mode (and Esc / button exits back to Studio).
2. **`WebUI/src/components/StageMode.jsx` + styles in `WebUI/src/styles.css`:**
   - **Top stage bar:** Active Song / Rig title, Prev/Next Song buttons, large BPM + MIDI Clock live badge, IN/OUT meters, big **Tuner** trigger, **Perform / Edit** lock toggle, and **Exit Stage** button.
   - **Scene Pad Grid (1–8):** Large high-contrast pads showing Scene number, name, active chains summary, optional BPM / Drum PC badge, and learned MIDI badge (`Ch16 CC20` / `PC 3`). In **Perform** mode, clicking a pad switches immediately. In **Edit** mode, each pad shows **Capture current**, **Rename / Drum PC / BPM**, **MIDI Learn**, and **Clear**.
   - **Stompbox Strip (up to 8):** Tactile stomp switches for individual chain or slot toggles, with live lit state and MIDI Learn in Edit mode.
   - **Live Chain Meters Strip:** Compact read-only meters + active/trails/MIDI status per chain so you can see guitar & keyboard levels at a glance.
   - **Stage Song Chart (optional):** When a Song is active (or selected from the setlist picker), displays the song's sections, large chord progression, and lyrics cleanly alongside the pads.
   - **Rig Manager drawer (Edit mode):** Save current chains + scenes + stompboxes as a named Rig, load/delete saved Rigs, and link a Rig to the active Song.

## Acceptance criteria

- `npm run build` succeeds cleanly.
- `BridgeEventParity` and `SongModel` tests pass.
- Perform mode locks out destructive edits; Edit mode exposes Rig, Scene, Stompbox, Drum PC, and MIDI Learn controls.
