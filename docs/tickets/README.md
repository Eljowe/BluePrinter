# Tickets

Local issue tracker for BluePrinter. One markdown file per ticket, numbered in
creation order (`NNNN-slug.md`). This repo does **not** use GitHub Issues; tickets
are versioned alongside the code and reviewed like any other change.

The full convention (file format, statuses, operations) lives in
`docs/agents/issue-tracker.md`; the triage role strings are in
`docs/agents/triage-labels.md`.

## Convention

Each ticket starts with YAML frontmatter:

```yaml
---
id: "0001"
title: "..."
status: ready-for-agent   # ready-for-agent | ready-for-human | needs-triage | needs-info | wontfix
blocked_by: []            # ticket ids that must be closed first, e.g. ["0001"]
---
```

- **status** mirrors the triage roles in `docs/agents/triage-labels.md`.
- **blocked_by** uses local ticket ids (not `#` numbers).
- Sections: Problem, Current behaviour, Required change, Acceptance criteria,
  Docs, Files, Out of scope.

## Index

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0001](0001-rework-monitor-input-output-loop-level.md) | Rework the Monitor section: Input/Output in dB, remove Dry, add Loop level | done | — |
| [0002](0002-metering-clip-latches-db-scale.md) | Add record/output metering, dB meter scale, and clip latches | done | 0001 |
| [0003](0003-monitor-only-chain-solo-mute.md) | Monitor-only chain solo/mute | done | — |
| [0004](0004-per-snippet-gain-normalize.md) | Per-snippet playback gain + normalize | done | — |
| [0005](0005-overdub-clip-guard.md) | Overdub clip guard: loop clip latch + overdub level | done | 0001 |
| [0006](0006-overdub-count-in-alignment.md) | Looper overdub count-in misaligns the layer with the loop downbeat | done | — |
| [0007](0007-cropped-loop-second-cycle-start.md) | Cropped looper: second cycle sounds like it restarts late (wrap crossfade pre-plays the loop head) | done | — |
| [0008](0008-overdub-crop-layer-offset.md) | Overdub capture with a start-cropped loop writes the layer over the loop tail | done | — |
| [0009](0009-loop-grid-quantization.md) | Looper: non-grid loop length makes the downbeat drift (second cycle starts late) | done | — |
| [0010](0010-reintroduce-global-dry-level.md) | Reintroduce a global Dry level (monitor + capture) | done | — |

### Phase 0 — Safety net

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0011](0011-windows-ci-build-pipeline.md) | Windows CI build pipeline (GitHub Actions) | done | — |
| [0012](0012-ctest-harness-pure-logic-tests.md) | CTest harness + pure-logic unit tests | done | 0011 |
| [0013](0013-bridge-event-name-parity-check.md) | Automated parity check for bridge event names | done | 0012 |
| [0014](0014-context-md-and-adrs.md) | Add CONTEXT.md and ADRs for the load-bearing decisions | done | — |

### Phase 1 — Release-ready polish

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0015](0015-code-signing-release-binaries.md) | Code-sign the installer and binaries | ready-for-human | — |
| [0016](0016-crash-diagnostics-report-flow.md) | In-app crash diagnostics report flow | done | — |
| [0017](0017-accessibility-keyboard-nav-pass.md) | Accessibility and keyboard-navigation pass | done | — |
| [0018](0018-first-run-empty-state-onboarding.md) | First-run empty states and onboarding hints | done | — |
| [0019](0019-release-checklist-doc.md) | Single ordered release checklist | done | — |

### Phase 2 — Hands-free control

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0020](0020-global-keyboard-transport-shortcuts.md) | Global keyboard transport shortcuts | done | — |
| [0021](0021-midi-footswitch-cc-learn.md) | MIDI footswitch / CC control with learn | wontfix | — |

### Phase 3 — Capture workflow

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0022](0022-fixed-length-n-bar-loop-capture.md) | Fixed-length N-bar loop capture | done | — |
| [0023](0023-take-overdub-punch-in.md) | Take recorder overdub / punch-in | done | — |

### Phase 4 — Library & import

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0024](0024-audio-drag-drop-import.md) | Audio drag-drop and Import into the library | done | — |
| [0025](0025-audio-export-formats-bounce-loop.md) | Export audio in multiple formats and bounce a loop | done | — |
| [0026](0026-midi-file-export.md) | MIDI file (.mid) export | wontfix | — |

### Phase 5 — Decomposition

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0027](0027-decompose-pluginprocessor-deep-modules.md) | Decompose PluginProcessor into deep modules | in-progress | 0011, 0012 |
| [0041](0041-restore-user-state-dead-code.md) | `restoreUserState` is dead code: tag names lost, DAW self-heal anchor unset | done | — |

### Phase 6 — Test depth

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0029](0029-audio-path-render-modules.md) | Audio-path render modules + golden tests | done | 0012 |

### Phase 7 — Candidate roadmap (untriaged)

Brainstormed extensions. They start `needs-triage` and flip per ticket once grilled
and briefed.

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0030](0030-loop-layer-undo-redo.md) | Undo/redo for looper overdub layers | done | — |
| [0031](0031-interactive-loop-waveform-crop-zoom.md) | Interactive loop waveform: drag crop handles and zoom | done | — |
| [0032](0032-time-signatures.md) | Time signatures beyond 4/4 | done | — |
| [0033](0033-named-chain-presets.md) | Named VST3 chain presets | done | — |
| [0034](0034-builtin-tuner.md) | Built-in tuner | done | — |
| [0035](0035-library-curation-setlists-favorites.md) | Library curation: setlists, favourites and bulk edits | done | — |
| [0036](0036-reverse-halfspeed-loop.md) | Reverse and half-speed loop playback | done | — |
| [0037](0037-multi-take-comping.md) | Multi-take recording and comping | done | — |
| [0038](0038-stem-per-chain-export.md) | Stem export: render each chain separately | in-progress | — |
| [0039](0039-auto-update-check.md) | Update check and in-app upgrade notice | ready-for-agent | 0015 |
| [0040](0040-plugin-manager-scan-ui.md) | Plugin manager: scan status, browse and quarantine control | done | — |

### Phase 8 — Cross-platform (macOS + Linux)

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0028](0028-cross-platform-macos-linux.md) | Cross-platform support: macOS and Linux builds (spec) | done | — |
| [0042](0042-portable-build-foundation-ci.md) | Portable build foundation + macOS/Linux CI | done | — |
| [0043](0043-portable-crash-diagnostics.md) | Portable crash diagnostics (macOS/Linux) | done | — |
| [0044](0044-macos-packaging.md) | macOS packaging (unsigned) | done | — |
| [0045](0045-linux-packaging.md) | Linux packaging (AppImage + .deb) | done | — |

### Phase 9 — Candidate roadmap (next, untriaged)

Brainstormed after 0028 closed. All start `needs-triage`; grill + brief each
before claiming.

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0046](0046-plugin-delay-compensation.md) | Plugin delay compensation for parallel chains | in-progress | — |
| [0047](0047-chain-cpu-latency-readout.md) | Per-chain CPU and reported latency readout | done | — |
| [0048](0048-monitor-clip-guard.md) | Monitor/output clip guard | in-progress | — |
| [0049](0049-tap-tempo.md) | Tap tempo | done | — |
| [0050](0050-click-subdivisions.md) | Click subdivisions and accents | done | — |
| [0051](0051-backing-track-import.md) | Backing-track import with tempo/key detection | needs-triage | — |
| [0052](0052-tempo-locked-loop-playback.md) | Tempo-locked (time-stretched) loop playback | needs-triage | — |
| [0053](0053-practice-scale-helper.md) | Practice helper: scale/chord overlay from the detected key | done | — |
| [0054](0054-take-melody-extraction.md) | Take melody extraction: piano-roll, note/key readout and synth audition | done | — |
| [0055](0055-library-snippet-melody.md) | Library snippet melody: analyse existing snippets and draw the piano-roll in the card | done | 0054 |
| [0056](0056-load-snippet-into-looper.md) | Load a library snippet into the looper to overdub and save a new version | done | — |
| [0057](0057-snippet-playback-seek.md) | Seek snippet playback from the library waveform | done | — |
| [0058](0058-songwriting-chord-helper.md) | Songwriting helper: chord suggestions from a scale, piano and fretboard note picker | done | — |
| [0059](0059-sticky-quick-monitor-bar.md) | Sticky quick-monitor bar: keep the monitor knobs and practice tools reachable while scrolled | in-progress | — |
| [0060](0060-ui-zoom-and-window-maximise.md) | UI zoom percentages and a maximise-window toggle | done | — |
| [0061](0061-find-scales-from-notes.md) | Find scales from selected notes in the Chords tool | done | — |
| [0062](0062-fill-screen-fluid-width.md) | Fill the screen: maximise to the whole work area and let the UI use the width | done | — |

### Phase 10 — Structural debt (audit follow-ups)

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0063](0063-split-app-and-styles.md) | Split App.jsx and styles.css into feature modules | needs-triage | — |
| [0064](0064-reduce-agents-context-budget.md) | Reduce the always-loaded AGENTS.md context budget | done | — |

Themes: **audio integrity** (0046–0048) and **practice & songwriting**
(0049–0054). Suggested order: 0046 → 0049/0050 → 0051 → 0052, with 0047/0048,
0053 and 0054 as smaller follow-ups.

**0046 (PDC) is `in-progress`** — implemented, pending the manual Windows
smoke test with a latency-reporting plugin; see its Agent Brief. **0048 (clip
guard) is `in-progress`: implemented, pending the manual real-WebView2/DAW
smoke test.** **0047 (CPU/latency readout) and 0053 (practice scale
helper) were triaged and are now implemented, `done`.** **0049 (tap tempo)** and
**0050 (click subdivisions)** were triaged, implemented and are now `done`.
**0054–0057** (take melody extraction, library-snippet melody, snippet-to-looper
load, snippet playback seek) were also implemented, all `done`. 0051 and 0052
still start `needs-triage`.

### Phase 11 - Song builder

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0065](0065-song-builder.md) | Song builder: plan sections, chords and recordings | in-progress | - |
| [0066](0066-song-rehearsal-click-transport.md) | Song rehearsal: click-only transport with a live section/chord highlight | in-progress | 0065 |
| [0067](0067-song-section-lyrics.md) | Song sections carry lyrics | in-progress | 0065 |
| [0068](0068-song-builder-v2.md) | Song builder v2: the song owns its takes | in-progress | - |
| [0069](0069-save-dry-di-signal.md) | Save companion dry (DI) signal alongside fresh captures | in-progress | - |

### Phase 12 - Stage Mode & Live Rigs

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0070](0070-stage-mode-audio-and-rig-core.md) | Stage Mode Phase 1: Audio spillover, MIDI controller map, outbound PC and LiveRig store | in-progress | - |
| [0071](0071-stage-mode-processor-and-bridge.md) | Stage Mode Phase 2: Processor live-rig orchestration, MIDI Learn and bridge events | in-progress | 0070 |
| [0072](0072-stage-mode-ui.md) | Stage Mode Phase 3: Full-screen Stage Mode UI (Perform / Edit) | in-progress | 0071 |

### Phase 13 - Jam Mode (Live Techno Groovebox + Synced Multi-Track Looper)

| Ticket | Title | Status | Blocked by |
| ------ | ----- | ------ | ---------- |
| [0073](0073-jam-mode-sequencer-and-looper-core.md) | Jam Mode Phase 1: 4-Lane Step Sequencer and 4-Lane Clock-Synced Looper Core | done | - |
| [0074](0074-jam-mode-processor-and-bridge.md) | Jam Mode Phase 2: Processor Integration, Outbound MIDI Notes, MIDI Learn & Jam Set Store | done | 0073 |
| [0075](0075-jam-mode-ui.md) | Jam Mode Phase 3: Studio \| Jam \| Stage Workspace UI | done | 0074 |
| [0076](0076-jam-mode-verification-and-docs.md) | Jam Mode Phase 4: Hardware Smoke Test, Bounce Stems & Documentation | in-progress | 0075 |
| [0077](0077-jam-piano-roll-and-midi-record.md) | Jam Mode: Polyphonic Inline Piano Roll and Live MIDI Keyboard Overdub Recording | done | 0075 |

0065 is the **plan + record** scope agreed on 2026-11-21: a third Song tab with
sections, chords, melody notes, per-section loop/take capture and attach, a
copyable chart and setlist creation. Rehearsal (a click-only transport with a
live section/bar/chord highlight) is designed as the fast follow, not v1.

0068 takes the next step: the song becomes a project that owns its own takes
(app-data song folder, several takes per section, autosave, fixed-grid playback
and mixdown export) instead of linking library snippets. It also fixes the Link
picker ordering/cap so a just-saved take is visible. It is a plan awaiting approval
ADR-0010 now records the decision; 0068 is implemented and awaits the manual WebView2 smoke test before `done`.

## Roadmap notes

- Ordered by risk-reduction first, then user-visible wins, with the refactor
  (0027) trailing behind the tests + CI that make it safe.
- Tickets marked `needs-info` / `needs-triage` have open decisions in the body
  and are not ready for an AFK agent yet.
- **Cross-platform (0028)** was green-lit on 2026-09-13 and supersedes ADR-0001
  with ADR-0006. Implemented by 0042 (portable build + CI), 0043 (POSIX crash
  diagnostics), 0044 (macOS `.dmg`) and 0045 (Linux `.deb` + AppImage) — all
  done. The per-platform install/launch smoke tests are human steps tracked in
  0042/0044/0045.
- **Phase 7** is exhausted (0039 still sits behind 0015 so update delivery only
  ever ships signed binaries). **Phase 9** is the next untriaged candidate set:
  audio integrity (0046 PDC, 0047 CPU/latency, 0048 clip guard) and practice &
  songwriting (0049 tap tempo, 0050 click subdivisions, 0051 backing track,
  0052 time-stretch, 0053 scale helper, 0058 chord scratchpad). **0058 is
  implemented and `done`; 0061 adds reverse scale lookup to it and is also
  `done`.** **0060 (UI zoom + maximise)** and **0062 (fill the screen + fluid
  width)** are implemented and `done` (the C++ build still needs a Windows/CI
  pass; the WebUI, bridge parity and pure-math checks are green).
- **Phase 10** holds the two remaining structural findings from the safety audit:
  0063 (split `App.jsx`/`styles.css`) is `needs-triage` because it needs a real
  WebView2 visual check, and 0064 (trim the always-loaded `AGENTS.md`, now 14.7 KB with the mechanics in `docs/architecture/`) is
  `ready-for-agent` — mechanical, no design decisions, but must not lose a fact.
