---
id: "0069"
title: "Save companion dry (DI) signal alongside fresh captures"
status: in-progress
blocked_by: []
---

# Save companion dry (DI) signal alongside fresh captures

## Problem

BluePrinter prints `recordingMixBuffer` (processed chains + dry scaled by `dryLevel`).
When recording guitar through an amp-sim chain, the player turns `Dry` down to −60 dB so raw DI does not leak into the amp tone — which also makes the 0038 `Dry` stem effectively silent and leaves no way to re-amp a great take later. In addition, `MelodyAnalyzer` and `KeyDetector` run on the distorted/reverbed wet mix rather than the clean input.

## Solution implemented

1. **Persisted `Save DI` toggle (`saveDryEnabled`, default off)** in the sync strip (`SyncControls.jsx`), persisted in both `PropertiesFile` and host state (`getStateInformation`/`setStateInformation`).
2. **Real-time safe audio capture (`PluginProcessor`)**:
   - Preallocates `dryRecordBuffer` alongside `recordBuffer` in `prepareToPlay`.
   - On fresh **Take**, **Loop**, and **Song** captures (never overdubs), taps pristine, post-Input-gain, undelayed `chainInputBuffer` at `sourceOffset = 0` under `recordLock.tryEnter()`. Because wet captures skip the leading `L` PDC frames while `chainInputBuffer` is undelayed, truncating/padding to the wet capture's final length gives exact sample-for-sample alignment with zero extra delay line.
   - Silent captures (peak < `1e-5`, e.g. MIDI-only synth takes) are discarded on finalise so dead silence is never written to disk.
3. **Companion 24-bit storage**:
   - **Take stack (`TakeRecorder`)**: each take optionally owns `dryAudio`, trimmed identically to the wet take, with Wet/DI review audition (`setTakeReviewDry`). Overdubbing clears `dryAudio` and stores it in `UndoSnapshot` so undoing an overdub restores it.
   - **Looper (`Looper`)**: fresh loops hold `dryAudio` (cropped to match `start`/`length` on bounce; cleared on overdub, snippet load, or clear).
   - **Library (`SnippetLibrary`)**: saved as a **24-bit WAV** inside `<library>/dry/<basename>-dry.wav` and linked via `"dryFile"` in the JSON sidecar. Because `loadFromFolder` scans non-recursively, dry files never appear as duplicate snippet cards. `deleteSavedFiles` cleans up the companion dry WAV; `loadDryAudio` decodes it on demand.
   - **Songs (`SongStore` / `SongAudioStore`)**: saved as a **24-bit WAV** at `takes/<sectionId>-<takeId>-dry.wav`, referenced by `SongTake::dryFile`, and trashed/deleted alongside the take.
4. **Cleaner Melody & Key analysis**: `analyzeTakeMelody`, `analyzeSnippetMelody`, and `detectSnippetKeyAndNotes` automatically prefer the companion dry signal when available.
5. **UI & Bridge**:
   - Events: `frontendSetSaveDry`, `frontendSetTakeReviewDry`, `frontendExportSnippetDry`, `frontendExportSongTakeDry`, plus optional `dry` flag on `frontendStartPlayback`.
   - `SyncControls`: **Save DI** toggle pill.
   - `TakeReview`: **Listen: Wet / DI** audition toggle when `takeHasDry`.
   - `SnippetCard`: **DI** badge, **Play DI / Stop DI** audition, and **Export DI** action.
   - `Song`: **DI** badge and **Export DI** action per song take.

## Remaining

- Manual Windows smoke test with a guitar/amp-sim chain: enable **Save DI**, record a take, loop, and song section with `Dry` at −60 dB, confirm Wet/DI A/B audition, `dry/` companion 24-bit WAV creation, Export DI, and reload without duplicate library cards.
