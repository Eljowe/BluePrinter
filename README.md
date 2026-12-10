# BluePrinter

**Capture guitar riffs, loop ideas, run your favorite VST3 amp sims, and sketch songs — in one clean studio workspace.**

Works standalone or inside your DAW (**VST3** on Windows, macOS, and Linux; **AU** on macOS).

[![Releases](https://img.shields.io/github/v/release/Eljowe/BluePrinter?include_prereleases&style=flat-square&color=0033ff)](https://github.com/Eljowe/BluePrinter/releases)
[![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20macOS%20%7C%20Linux-141413?style=flat-square)](#download--install)
[![Formats](https://img.shields.io/badge/formats-Standalone%20%7C%20VST3%20%7C%20AU-0f766e?style=flat-square)](#download--install)
[![Build](https://img.shields.io/github/actions/workflow/status/Eljowe/BluePrinter/build.yml?branch=master&style=flat-square&label=CI)](https://github.com/Eljowe/BluePrinter/actions/workflows/build.yml)
[![License](https://img.shields.io/github/license/Eljowe/BluePrinter?style=flat-square&color=64635c)](LICENSE)

![BluePrinter Workspace in Light Mode](docs/screenshots/workspace-light.png)

---

## Why BluePrinter

Most guitar ideas vanish while you wait for a full DAW to boot, load plugins, and arm tracks. BluePrinter opens straight into your rig: your amp sims and effects are already live, the metronome is one click away, and pressing **Space** records immediately. Everything saves as standard **WAV files** in your own folder — no proprietary lock-in.

---

## What You Can Do

- **Record & Overdub Takes** — Hit **Space** to capture up to 2 minutes per take. Compare your last 8 takes, scrub and trim the best section, layer overdubs with undo, and extract a melody line to hear it back.
- **Audio Looper** — Record free-length or locked `1 / 2 / 4 / 8`-bar loops with count-in, drag handles to crop beats, undo/redo overdub layers, flip to **Reverse** or **Half-speed**, and save any loop straight to your library.
- **Parallel VST3 FX Chains** — Run amp sims, reverbs, vocal chains, and MIDI synths side by side without them clashing. Set input routing, volume, solo/mute, and choose which chains get recorded into your takes. Save favorite rigs as presets.
- **Song Builder & Rehearsal** — Turn riffs into songs with sections (`Intro`, `Verse`, `Chorus`, `Bridge`), chord progressions, lyrics, and per-section takes. Practice through your arrangement with live click-synced highlighting.
- **Tuner & Harmonic Analysis** — Tune silently with the built-in chromatic tuner, or open the **Analysis** workbench to see live notes light up across a piano, a 24-fret guitar fretboard, scale finder, and in-key chord pads.
- **Organized Snippet Library** — Search takes by name, notes, auto-detected key, colour tags, favourites, or setlists. Drag and drop `WAV`, `AIFF`, `FLAC`, `OGG`, or `MP3` files to import, and export audio or individual chain stems.
- **Flexible Studio Workspace** — Switch between Light and Dark studio themes, drag pane dividers to fit your screen, zoom smoothly, and sync external drum machines or pedals with tap tempo and MIDI clock.

---

## Screenshots

### Studio Dark Mode
![BluePrinter in Studio Dark Mode](docs/screenshots/workspace-dark.png)

### Harmonic Analysis Workbench
Live pitch tracking across the piano, 24-fret fretboard, scale finder, and chord pads.

![BluePrinter Harmonic Analysis Workbench](docs/screenshots/analysis-workbench.png)

### Song Builder
Sketch sections, chords, lyrics, and per-section takes, then rehearse with the click.

![BluePrinter Song Builder](docs/screenshots/song-builder.png)

---

## Download & Install

Grab the latest installer from the [Releases page](https://github.com/Eljowe/BluePrinter/releases).

- **Windows 10 / 11:** Run `BluePrinterSetup-<version>.exe`. Installs both the **BluePrinter** standalone app and the **VST3** plugin automatically. *(Not yet code-signed — if SmartScreen prompts, click **More info → Run anyway**.)*
- **macOS 11+ (Apple Silicon & Intel):** Open `BluePrinter-<version>.dmg`, drag **BluePrinter.app** to Applications, and copy the VST3 / AU bundles into `~/Library/Audio/Plug-Ins/`. *(Unsigned build — right-click → **Open** on first launch.)*
- **Linux (Ubuntu 22.04+):** Run `sudo apt install ./BluePrinter-<version>.deb` to install the standalone app and VST3 plugin.

---

## Keyboard Shortcuts

| Key | Action |
| --- | --- |
| `Space` | Start / stop recording (Take or Looper) or toggle Song playback |
| `Enter` | Save selected take to library |
| `Delete` / `Backspace` | Discard selected take |
| `Esc` | Stop playback or close popover |
| `Ctrl/Cmd + Z` | Undo last overdub layer |
| `Ctrl/Cmd + +/-/0` | Zoom UI in / out / Fit |

---

## Troubleshooting

If a third-party plugin crashes or fails to load, click **Diagnostics** in the bottom bar to copy a support report (no audio included) or open your settings folder. BluePrinter automatically quarantines crashing plugins on restart so your rig stays usable.

---

<details>
<summary><strong>Building from Source & Developer Docs</strong></summary>

### Prerequisites
- CMake 3.22+, Node.js 18+, and a **JUCE 8.0.14** source tree (`-DJUCE_DIR=...`).
- **Windows:** Visual Studio 2022 (C++ Desktop), WebView2 SDK, and apply [`cmake/patches/juce-webview2-additional-args.patch`](cmake/patches/juce-webview2-additional-args.patch) to JUCE.
- **macOS / Linux:** Stock JUCE 8.0.14 + Xcode CLI tools (macOS) or WebKitGTK 4.1 dev packages (Linux — see [`.github/workflows/build.yml`](.github/workflows/build.yml)).

### Build & Test
```bash
# 1. Build WebUI
cd WebUI && npm install && npm run build && cd ..

# 2. Configure & build Release targets
cmake -S . -B build -DJUCE_DIR="C:/JUCE/JUCE"
cmake --build build --config Release --target BluePrinter_Standalone BluePrinter_VST3

# 3. Run unit tests
cmake --build build --config Debug --target BluePrinterTests
ctest --test-dir build -C Debug --output-on-failure
```

### Architecture & Contributor Docs
- [`CONTEXT.md`](CONTEXT.md) — module map and invariants
- [`docs/architecture/`](docs/architecture/README.md) — audio path, chain restore, WebUI bridge, CI
- [`docs/adr/`](docs/adr/) — architecture decision records
- [`docs/release-checklist.md`](docs/release-checklist.md) — release checklist

</details>

---

## License

Licensed under [LICENSE](LICENSE).
