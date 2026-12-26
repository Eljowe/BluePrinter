# Flexible I/O, Plugin Hosting & Hardware Compatibility

This document audits BluePrinter's audio/MIDI I/O architecture across diverse hardware interfaces,
DAWs, and third-party plugins, records the flexible routing guarantees implemented in `ChainRouting`,
`PluginChain`, and `PluginProcessor`, and lists the remaining platform/format roadmap items.

## 1. Are FX Chain IN/OUT Channel Counts Fixed?

**No — both IN and OUT routing are flexible, and every hosted plugin slot automatically adapts its
channel width:**

- **Bus width (up to 32 IN / 32 OUT)**: `BluePrinterAudioProcessor::isBusesLayoutSupported` accepts
  independent input and output bus widths from **1 to 32 channels** (`ChainRouting::maxBusChannels`).
  - The declared default bus remains `7.1` (8ch) because VST3 forbids `discreteChannels()` as a
    default layout, while DAWs and multi-channel drivers can negotiate any standard or discrete
    layout from 1 to 32 channels.
- **Per-chain Input selection (`inputMask`, 32-bit)**:
  - Each chain selects any subset of hardware input channels `1..N` (up to 32).
  - `ChainRouting::copyInputChannels` compacts selected channels onto the chain's first channels
    (`0, 1, ...`) so a guitar on Input 4 or a stereo synth on Inputs 5–6 feeds any plugin cleanly.
  - **Mono-to-Stereo centering (`centerMono = true`)**: when a single input channel is selected (e.g.
    a mono guitar on Input 1 or vocal mic on Input 3), it is duplicated onto both `ch 0` and `ch 1`
    of the chain's stereo scratch buffer so stereo amp sims, choruses, and reverbs run centered
    instead of hard-panned left. Selecting 2 channels (`In 1+2` or `In 3+4`) preserves true stereo.
- **Per-slot Channel Adapter (`PluginChain::runSlotAdapted`)**:
  - Each loaded `ChainSlot` preallocates a private `slotBuffer` on the message thread sized to
    `max(2, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels())` samples.
  - On the audio thread (zero allocations, zero locks):
    - **Stereo-on-stereo fast path**: when the plugin's I/O matches the chain buffer width exactly,
      `plugin->processBlock` runs directly with zero copy.
    - **Mono-in / mono-out plugins (1-in / 1-out)** inside a stereo chain: stereo `(L + R) * 0.5` is
      summed into `slotBuf[0]`, processed, and copied back to both `L` and `R` — eliminating the
      "distorted left ear, dry right ear" bug.
    - **Mono-in / stereo-out plugins (1-in / 2-out)**: read mono `slotBuf[0]`, write true stereo
      `slotBuf[0..1]`.
    - **Sidechain-capable plugins (e.g. 4-in / 2-out FabFilter Pro-C 2 / Pro-Q 3)**: auxiliary
      sidechain inputs (`ch 2..3`) are cleared to silence before every block so plugins never assert
      or read uninitialized memory on a 2-channel interface.
    - **Multi-output synths & samplers (e.g. 0-in / 16-out Kontakt, Superior Drummer, Addictive Drums)**:
      the plugin runs safely on its full 16/32-channel `slotBuffer`, and its main stereo output
      (`ch 0..1`) flows into downstream FX and the mix.
    - **0-output plugins (MIDI FX / analyzers)**: leave the chain's audio untouched.
    - **Mono interfaces (1-in / 1-out)**: `chainScratchBuffer` is always allocated to at least 2
      channels (`max(2, inChannels, outChannels)`), so stereo VST3 plugins still run safely.
- **Per-chain Output Pair routing (`outputChannelOffset`)**:
  - When the host/interface exposes more than 2 output channels, each FX chain shows an **Out** pair
    selector (`1-2`, `3-4`, `5-6`, …) persisted with the chain state (`frontendSetChainOutput`).
  - Monitor audio sums into the selected output pair via `ChainRouting::sumIntoAtOffset` — e.g.
    Guitar → `Out 1-2`, Synth → `Out 3-4`, Vocals → `Out 5-6` for separate FOH sends.
  - **Safe unplug fallback**: if a project configured for `Out 3-4` is opened on 2-channel laptop
    speakers, `sumIntoAtOffset` automatically falls back to `Out 1-2` so no chain goes silent.
  - **Capture mix independence**: `recordingMixBuffer` always sums all `recordOnCapture` chains onto
    stereo `0-1`, so takes, loops, stems, and song recordings work identically regardless of monitor
    output routing.

## 2. Compatibility Matrix

| Dimension | Current Support | Notes & Edge Cases |
| --- | --- | --- |
| **Audio Interfaces** | 1–32 IN / 1–32 OUT (independent) | Mono USB interfaces, 2×2, 4×4, 8×8, 16–32ch mixers/Dante. JUCE's stock `StandaloneFilterWindow` caps its Audio/MIDI Settings channel picker at the declared default bus size (8ch / 7.1); BluePrinter's custom standalone wrapper opens the full 1–32ch range, and DAWs negotiate any layout up to 32ch. |
| **Audio Drivers** | Windows: ASIO (incl. FlexASIO), WASAPI, DirectSound; macOS: CoreAudio / Aggregate; Linux: ALSA / PipeWire / JACK | `JUCE_ASIO=1` on Windows; block-size chunking handles arbitrary/oversized host buffers safely. |
| **VST3 Effects** | Mono (1/1), Mono→Stereo (1/2), Stereo (2/2), Sidechain (4/2), Surround (up to 32ch) | Per-slot `slotBuffer` adapter prevents channel-count assertions and mono hard-panning. |
| **VST3 Instruments** | 0-in/2-out synths, 0-in/16–32-out multi-out samplers | Per-slot adapter allocates full output count, clears input buffer, and routes main stereo out. |
| **MIDI Controllers & Pedals** | Any USB/DIN MIDI device; CC (momentary/latching), Program Change, Note-On, Ch 1–16 | `MidiControllerMap` auto-consumes matched footswitch messages before chains see them; `pendingAllNotesOff` prevents stuck synth notes on scene switch. |
| **Hardware Drum Machines / Sync** | Outbound MIDI Clock (Start/Stop/24 PPQN) + Outbound Program Change | Lock-free `MidiSendQueue` sends PC before Start so patterns launch on beat 1. |
| **DAW Hosts** | VST3 (Win/macOS/Linux), AU (macOS) | Independent in/out bus negotiation works in Ableton, Reaper, Logic, Cubase, FL Studio, Studio One. |

## 3. Recently Completed Compatibility Upgrades & Remaining Roadmap

### Implemented
1. **Multi-plugin VST3 bundles (sub-plugin selection by UID)**:
   - `Vst3Library::describeVst3File` publishes `pluginId` (`PluginDescription::createIdentifierString()`);
     `PluginChain` selects matching sub-plugins by UID (falling back to `types.getFirst()` when
     empty), allows distinct sub-plugins from one bundle in the same chain, and persists `pluginId`.
2. **AudioUnit (AU) plugin hosting on macOS**:
   - Enabled `JUCE_PLUGINHOST_AU=1` under `if(APPLE)` in `CMakeLists.txt`, registered
     `juce::AudioUnitPluginFormat` in `PluginChain` and `Vst3Library`, and added `.component`
     bundle recognition on macOS.
3. **Dedicated Click / Metronome output routing**:
   - Added persisted `clickOutputChannelOffset` (`frontendSetClickOutput`) and a **Click Out** pair
     selector (`1-2`, `3-4`, `5-6`, …) in the Click sound popover when `outputChannels > 2`, with
     automatic fallback to `Out 1-2` on stereo devices.
4. **Custom Standalone wrapper (`JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1`, `Source/StandaloneApp.cpp`)**:
   - Standalone target only (CMake `target_compile_definitions`/`target_sources` on
     `BluePrinter_Standalone`); VST3/AU keep the stock entry point. The app shell mirrors
     `juce::StandaloneFilterApp` with identical `PropertiesFile` options, so existing
     `BluePrinter.settings` files load unchanged.
   - **Up to 32 IN / 32 OUT hardware channels**: the holder declares a `{32, 32}` channel
     configuration and `BluePrinterStandaloneFilterWindow` intercepts **Options → Audio/MIDI
     Settings** (JUCE's `showAudioSettingsDialog()` is non-virtual and caps at the processor's
     default 7.1 layout), opening an `AudioDeviceSelectorComponent` limited to
     `0..ChainRouting::maxBusChannels` per direction.
   - **Lock-free per-MIDI-device routing**: `StandaloneMidiRouter` unregisters the stock
     `AudioProcessorPlayer` merged feed and registers itself per enabled MIDI input device,
     tagging events with their enabled-list index into the processor's `AbstractFifo` ring.
     `processBlockChunk` drains the FIFO, merges all events into `midiMessages` (so
     `MidiControllerMap` and Jam record see every device, with consumed footswitch messages
     reconciled out of the tagged copies), and device-pinned chains — `midiInputDevice`
     persisted per chain, `""` = All MIDI Devices, picked in the chain panel when >1 device
     is enabled — copy only their device's events (then the channel mask as usual). A
     pinned-but-absent device resolves to silent, never to All.

### Remaining

Nothing currently scheduled in this area.
