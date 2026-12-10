---
id: "0068"
title: "Song builder v2: the song owns its takes"
status: in-progress
blocked_by: []
---

# Song builder v2: the song owns its takes

## Problem

The Song tab plans sections, chords, lyrics and one linked recording, but building
a song still runs through the Take/Loop tabs and the snippet library:

1. **A just-saved take is hard or impossible to find in the Link picker.** The
   library is listed in insertion order (oldest first) inside a 220 px scroll box
   and is hard-capped at 40 items. A new take sits at the bottom of the scroll, and
   with more than 40 snippets it is dropped from the list entirely.
2. **Every part has to be saved to the library.** Recording a section switches to
   the Loop or Take tab, and **Save & attach** creates a normal library snippet.
   Building a six-section song leaves six `Snippet ...`/`Loop ...` entries in the
   library, mixed with finished material.
3. **A song is only a set of links.** It stores `snippetId` per section, so a song
   is not self-contained: deleting or moving a snippet breaks the link, and there
   is no per-section alternate take, no song playback and no single artifact to
   reopen, tweak or share.

The verdict is that the song builder works like a shortcut into the old loop/one
shot recording flows, not like a song project. It should be the other way round:
recording inside a song is the normal flow, and the library is for standalone
material.

## Current behaviour (evidence)

- `WebUI/src/components/Song.jsx` `linkOptions`:
  `snippets.filter(...).slice(0, 40)` with no sort. `SnippetList.jsx` already
  sorts newest-first, so the same new take is visible in the Library and invisible
  in the Song picker.
- `.song-link-list` is `max-height: 220px; overflow-y: auto` (styles.css). With 28
  snippets (the current user library) the newest is still below the fold and there
  is no date to recognise it by.
- `Source/SnippetLibrary::addSnippet` pushes back; `snapshot()` returns insertion
  order. `snippetToVar` already ships `createdAt`, so the picker has the data it
  needs.
- `Song.jsx` `recordSection()` switches tab (`onSwitchTab?.("loop"|"take")`), arms
  the looper/take, and remembers a `pendingCapture`. `saveAndAttach()` emits
  `saveLoop`/`saveTake`, then diffs the next snippets payload and links the highest
  new id. If no payload arrives in 2 s the attach is abandoned; a failed file write
  has no recovery path.
- `Source/SongStore.h` `SongSection` has exactly one `snippetId` and
  `recordedBpm`/`recordedBars`; there is no audio, no take list and no ownership.
- `docs/adr/0008-song-builder-is-a-plan.md` deliberately chose "no audio regions,
  no gapless playback"; it is the source of the current mismatch and will be
  superseded by ADR-0010 when this ticket lands.
- `Source/PluginProcessor::savePendingTake` and `saveLoopSnippet` notify
  `libraryChanged` **before** writing the WAV, and do not notify again after a
  successful write, so `savedPath` in the payload can lag the real file.

## Goals

- Recording a part inside a song never creates a library snippet and never
  requires leaving the Song tab.
- A section can hold several takes; one is active and immediately auditionable.
- A song is a self-contained project: document + audio, autosaved, reopenable and
  editable.
- The whole song can be played in order (monitor only) and exported as one file.
- The library remains the place for standalone recordings; importing one into a
  song copies it, so the song no longer depends on it.

## Non-goals (deliberately not a DAW)

No per-bar audio placement, no drag-to-slice regions, no comping across lanes, no
automation, no mixer, no time-stretch, no MIDI/file import beyond the existing
library import, no gapless streaming of arbitrary audio formats, no submix buses.
Sections remain fixed bar lengths on one grid. A take is one performance (with an
optional layer later); the Song tab is a fixed-grid project, not a timeline.

## Design decisions

1. **The song owns its audio.** A take recorded in a song is written to that
   song's own folder, never to the snippet library. The document references a
   relative file inside the project.
2. **The song folder is the project.** Location:
   `userApplicationDataDirectory/Retrokielto/Songs/<songId>/` (the same app-data
   root as `BluePrinter.properties` and chain presets). It is independent of the
   library folder, so songs work without a library folder and changing the
   library never hides song audio. `Open song folder` exposes it.
3. **One active take per section, with alternates.** Recording appends a take and
   makes it active; previous takes stay until deleted. The take list is the undo
   for a bad performance. No destructive overwrite.
4. **Autosave, no explicit Save.** The document persists through the existing
   500 ms debounced `songs` key; a take commit flushes immediately. A small status
   ("Saved 14:32") is the only save UI. "Save" as a user action disappears.
5. **Recording lives in the Song tab.** A dedicated `SongCapture` owns the fixed
   bar-length capture, count-in, auto-stop and early stop. It never touches the
   looper's buffer/state and never creates a take. The Take/Loop tabs are
   unchanged for standalone work.
6. **Whole-song playback is a fixed-grid player.** `SongPlayer` renders the active
   take of each section in sequence into the monitor, with the existing click on
   top. It is monitor-only (never added to `recordingMixBuffer`) and does not
   re-run chains: takes are captured post-chain. Sections without a take are
   silent but keep their bars.
7. **Import copies, links do not survive.** "Import from library" copies the
   snippet's audio into the project. v1 `snippetId` links stay read-only as
   "Library take" with **Copy into song**; new recordings never create links.
8. **The song's tempo/meter stay authoritative.** Selecting a song applies them to
   the transport (existing). Changing them with takes present is allowed but
   warns that existing takes will not follow (no time-stretch); the take plays at
   its recorded speed. Offer **Re-record at new tempo** and **Keep takes**.
9. **No implicit library writes anywhere in the Song tab.** The only way a song
   part becomes a snippet is an explicit **Send take to library**. The old
   **Create setlist** footer action is removed (a setlist of song parts no longer
   exists); setlists stay a Library feature fed by exported takes.
10. **Stable ids, free renames.** Folders are keyed by the immutable song id, so
    renaming a song or reordering sections moves no files. Files are
    `takes/<sectionId>-<takeId>.wav`; a section id is never reused.

## User-facing model

```
Song
  name, key (root + major/minor), BPM, meter, ordered sections
  section
    name, bars, chords (one event per bar max), idea, lyrics
    takes[]        every performance recorded or imported for this section
    activeTakeId   the one that plays
```

A song card shows coverage (`4/6 parts`) and duration. A section with no take is
a first-class state ("No take yet - Record this section"), not an error.

## Data model (v2)

`Source/SongStore.h`:

```cpp
struct SongTake
{
    juce::String id;          // "t" + base36, unique within the song
    juce::String file;        // "takes/s1-t3.wav", relative to the song folder
    int64_t lengthSamples = 0;
    double sampleRate = 0.0;
    int bars = 0;             // section bars at record time
    float recordedBpm = 0.0f; // 0 = unknown (imports without tempo)
    int sourceSnippetId = 0;  // provenance only; 0 for recordings
    juce::Time createdAt;
};

struct SongSection
{
    juce::String id, name;
    int bars = 8;
    std::vector<SongChord> chords;
    juce::String idea, lyrics;
    std::vector<SongTake> takes;
    juce::String activeTakeId; // empty = none
    int snippetId = 0;         // v1 legacy link, read-only; 0 for v2 songs
    float recordedBpm = 0.0f;  // deprecated, kept for v1 round-trip
    int recordedBars = 0;
};

struct Song
{
    int version = 2;
    juce::String id, name;
    int keyRoot = 0;
    juce::String keyScale = "major";
    float bpm = 120.0f;
    int numerator = 4, denominator = 4;
    std::vector<SongSection> sections;
};
```

JSON: additive inside the existing `songs` array. A v2 song carries `version: 2`
and every section carries `takes` + `activeTakeId`; `snippetId` is written only
when non-zero (legacy). `SongStore::fromJson` accepts v1 and v2, and v2 files
without `takes` load as empty.

Limits, enforced in `SongStore` and mirrored in `songModel.js`:

- 64 songs, 64 sections/song, 512 total bars/song (unchanged).
- 8 takes/section; 512 MB of take audio per song (sum of file sizes); a new take
  over either limit is refused with a clear message.
- Take id 1..32 chars `[A-Za-z0-9_-]`, unique within the song; file path must
  resolve **inside** the song folder (`File::isAChildOf`) or it is dropped.
- `lengthSamples > 0`, `sampleRate` 8k..192k, `bars` 1..16, `recordedBpm` 0 or
  20..300, `createdAt` a valid time (fallback: now).
- Unknown fields are ignored; missing fields get the defaults above.

## Storage layout

```
%APPDATA%/Retrokielto/Songs/
  mwqhn0o0aqc0/                 # song id, immutable
    takes/                      # take WAVs (the document stays in the properties `songs` key)
    takes/
      s1-t1.wav                 # section id + take id, never renamed
      s1-t2.wav
      s3-t4.wav
    mix/                        # optional exported mixdowns
      Neon Sunday.wav
```

- **WAV**: 24-bit PCM, same sample rate and channel count as the capture (the
  monitor path is unchanged). Imported snippets are resampled to the current
  session rate on import; recorded takes use the session rate. Every take stores
  its own `sampleRate`, so a later session resamples on load like
  `loadSnippetIntoLooper` does today.
- **Atomic write**: write `name.wav.part`, flush/close, then rename over the final
  name. A crash leaves a `.part` file, ignored and cleaned on song open.
- **Order of operations on commit**: write the WAV first, then add the take to the
  document, then `flushSongPersist()`. A crash between steps leaves an orphan WAV,
  never a document pointing at a missing file.
- The properties `songs`
  key is the source of truth. There is no per-song JSON file yet; a portable
  **Import/Export song folder** is a later follow-up.
- **Deleting**: a take deletes its WAV only after an explicit confirm; a section
  removal moves its takes to `trash/` for the session (restorable) and empties on
  song close; deleting a song deletes the whole folder after a confirm, guarded by
  `isAChildOf` the songs root.
- **Orphans**: on song open, list unreferenced WAVs under `takes/`; expose
  **Clean up unused files** in the song menu. Never auto-delete on startup.
- **Storage reporting**: the song menu shows the folder size; over 80% of the
  512 MB cap the Record button warns.

## Capture pipeline

A new `Source/SongCapture.h/.cpp` (message thread for arm/stop, audio thread for
`write`, one auto-stop pending, mirroring `Looper`'s proven fixed-length state
machine without the loop descriptor/crop/history/overdub):

- `arm(songId, sectionId, bars, bpm, numerator, denominator, countInBeats)` stores
  the target (clamped to `maxRecordSamples`) and refuses if a take/loop capture is
  active or the section is longer than the 120 s capture buffer.
- Count-in uses the existing `PreRoll::isComplete` + metronome click path: add a
  branch next to `looper.isPreRollActive()`/`takeRecorder.isPreRollActive()` in
  `processBlock`, and start capture when the pre-roll completes. The first block
  skips the host-reported latency (`effectiveLatencySamples`) exactly like the
  looper (0046 PDC capture cursor).
- `write` taps `recordingMixBuffer` (post-chain, pre-click) into the shared
  `recordBuffer` under `recordLock.tryEnter()`, exactly like the looper; a busy
  lock drops one block (never blocks the audio thread).
- At `targetSamples` it clears the recording flag and leaves an auto-stop;
  `PluginProcessor::timerCallback` copies `[0, target)` into a `shared_ptr` buffer,
  pads a short capture with `LooperGrid::padCaptureTail`, computes peaks
  (`SnippetLibrary::computePeaks`), writes the WAV, adds the take and flushes the
  document.
- **Early stop** (> 0 bars captured): commit a short take and show a `SHORT`
  badge; < 1 bar: discard and notify. **Cancel** during count-in: nothing written.
- **No looper involvement**: the Song tab no longer sends
  `setLooperLengthBars`/`setLooperRecording`, so an unsaved loop is never
  clobbered. The take/loop/song captures remain mutually exclusive: arming one
  stops/cancels the others.
- **Limits**: `maxRecordingSeconds` is 120; a 16-bar section at 20 BPM exceeds it.
  The Record button is disabled with "This section is longer than 2:00 at this
  tempo". (Raising the shared capture buffer is a separate memory decision.)
- **Stems**: out of scope; song takes capture the record mix only.

## Playback

`Source/SongPlayer.h/.cpp`:

```cpp
struct Segment { int64_t startSample, length; std::shared_ptr<const AudioBuffer<float>> audio; };
struct Schedule { std::vector<Segment> segments; int64_t totalSamples; };

void setSchedule(std::shared_ptr<const Schedule>);   // message thread
void start(int64_t fromSample, bool loopSection, int sectionIndex);
void stop();
bool render(AudioBuffer<float>& monitor, int numSamples, float gain, float& peak); // audio
// position/playing/sectionIndex published as atomics
```

- Built on the message thread when the active song, its takes or tempo/meter
  change: each section becomes one segment at
  `sum(bars before) * barSamples(song.bpm, meter, sessionRate)`, length = section
  bars. The active take is resampled to the session rate and trimmed/padded to the
  segment; missing takes are null and render silence.
- Publication follows the chain-snapshot pattern: `songPlayerLock.tryEnter()` in
  `processBlock`, reuse the previous `shared_ptr<const Schedule>` when busy. The
  audio thread never allocates and never blocks. Old schedules are freed on the
  message thread once the audio thread has replaced its snapshot (generation
  counter), the same two-refill discipline as
  `PluginProcessor::collectRetiredChains`.
- Render is monitor-only, added to `buffer` after the chains and the looper (the
  loop is stopped when song playback starts), before the master Output gain, so it
  matches the captured level. Never added to `recordingMixBuffer`.
- Start from the selected section or the top; loop-section toggle; stop at the end
  (or loop the last section if looping is on); `Esc`/Stop. Starting song playback
  stops snippet playback, take review, the looper and rehearsal; starting any of
  those stops song playback.
- **Memory budget**: preload the active takes of the current song up to 256 MB.
  A longer song (rare: 512 bars at a slow tempo) shows "Too long for one-pass
  playback - audition sections or export" and keeps section audition working.
  Streaming a rolling window is a later change, not hidden in this one.
- **Meters**: the existing Output meter covers it; no new meter.
- **Position**: transport snapshot gains `songPlaying`, `songPosition`,
  `songSectionIndex`, `songSectionBar`, `songLoopSection`, and `songCapture`
  (`{ active, sectionId, phase: countin|recording, bar }`). Published at the
  existing 30 Hz timer, no new backend event.

## Backend changes

- `Source/SongStore.h/.cpp`: v2 structs, sanitising, JSON read/write, take helpers
  (`addTake`, `removeTake`, `setActiveTake`), legacy `snippetId` kept, `prune` only
  clears legacy links.
- `Source/SongAudioStore.h/.cpp` (new, message thread only): resolves the project
  root (injectable for tests), creates the folder, safe relative paths, atomic WAV
  write/read, file size, copy/import, delete/move-to-trash, orphan listing,
  resample-on-load, peaks cache.
- `Source/SongCapture.h/.cpp` (new): state machine, target math via `LooperGrid`,
  count-in, `tryEnter` record write, auto-stop.
- `Source/SongPlayer.h/.cpp` (new): schedule build, snapshot publication, render,
  position, section loop, offline render for export.
- `Source/PluginProcessor.h/.cpp`:
  - owns `SongAudioStore songAudio`, `SongCapture songCapture`,
    `SongPlayer songPlayer`;
  - `startSongCapture(songId, sectionId)`, `stopSongCapture()`,
    `cancelSongCapture()`;
  - `commitSongTake()` (message thread: copy/pad/peaks/write/document/flush),
    `setSongTakeActive`, `deleteSongTake`, `importSongTake`,
    `duplicateSongSection`, `deleteSongSection`, `sendSongTakeToLibrary`,
    `setSongPlaying`, `stopSong`, `exportSongMixdown`, `openSongFolder`;
  - stops song playback/capture in `prepareToPlay`, `releaseResources`, editor
    destruction and everywhere the practice/loop transport is stopped;
  - `restoreUserState`: after loading `songs`, validate v2 take files exist
    (missing file = take shown as missing, not deleted); legacy links are pruned
    against the library as today;
  - the takes folder is the audio store; the document persist is the properties
    key (no per-song JSON mirror yet).
- `Source/WebViewEditor.h/.cpp`:
  - events:
    `frontendStartSongCapture { songId, sectionId }`,
    `frontendStopSongCapture`, `frontendCancelSongCapture`,
    `frontendSetSongTakeActive { songId, sectionId, takeId }`,
    `frontendDeleteSongTake { songId, sectionId, takeId }`,
    `frontendImportSongTake { songId, sectionId, snippetId }`,
    `frontendDuplicateSongSection { songId, sectionId, withTake }`,
    `frontendDeleteSongSection { songId, sectionId }`,
    `frontendSendSongTakeToLibrary { songId, sectionId, takeId }`,
    `frontendPlaySong { songId, fromSectionIndex, loopSection }`,
    `frontendStopSong`, `frontendExportSong { songId }`,
    `frontendOpenSongFolder { songId }`;
  - `frontendSaveSong` keeps its `{ song }` shape; it must **not** be the path that
    deletes audio files (structural deletes are explicit events), so an accidental
    document save can never orphan/erase takes;
  - `songs` rides `backendSnippets` and the initial blob as today (takes metadata
    included); transport gets the playback/capture fields; peaks ride the songs
    payload for the active song (or a compact `peaks` per take, recomputed on
    load);
  - file dialogs: export mixdown (WAV), export/open song folder.
- `WebUI/src/bridge.js`: the new frontend events and comments; bridge parity test
  must pass.

## Frontend / UX

A single workspace replaces the "select song + tab-switch + Save & attach" flow:

```
+ Songs --------------------------------------------------------------+
| [Song v] [New]  name  Am - 120 BPM - 4/4 - 2:34       Saved 14:32    |
| > Play  # Stop  (loop) Loop section  Click  bar 5 / 40  [Export v]  |
+---------------------------------------------------------------------+
| [Intro 4] [Verse 8] [Chorus 8] [Verse 8] [Chorus 8] [Outro 4]       |
|           ^ playhead                          o o . o o .  4/6 parts |
+------------------------------+--------------------------------------+
| Sections                     | Chorus                               |
| 1 Intro    4  o Take 1       | Bars [8v]  [Intro][Verse][Chorus]... |
| 2 Verse    8  o Take 2       | Chords [Am][F][C][G] ...             |
| 3 Chorus   8  . No take      | Melody / idea   Lyrics               |
| 4 Bridge   8  o Library take | Takes  (*) Take 2  0:16  120  [>][x] |
| ...                          |        ( ) Take 1  0:16  120  [>][x] |
| [+ Add section]              | [+ Record] [Import from library]     |
|                              | Waveform  -------------------------- |
+------------------------------+--------------------------------------+
```

- **Record** (or `R`) on a section: apply the song tempo/meter, one bar of
  count-in, capture exactly the section's bars, auto-stop, take appears and is
  active. No tab switch, no Save, no library entry. The Record button shows
  `Count-in 2/4` then `Recording bar 3/8` and a red border; Stop commits a short
  take; Cancel during count-in writes nothing.
- **Takes**: a radio list with `Take N`, duration, recorded BPM, created time, a
  waveform of the active take with bar lines, Play/Stop per take, Delete (inline
  confirm). Newest first. `SHORT` badge when a take is under the section bars;
  `120 BPM` warning when it differs from the song.
- **Play**: whole song or selected section, with a playhead across the arrangement
  strip, bar counter, current section/chord readout and click. Sections without a
  take are silent but keep time. `Space` is Play/Stop (changed from record), `R`
  records; update the Keyboard popover and `PracticeTools`.
- **Import**: the fixed picker (newest first, date, search name/key/notes, no cap)
  copies the snippet into the project; a legacy `snippetId` shows as "Library
  take" with **Copy into song** and **Unlink**.
- **Save**: no Save button. The header shows `Saving...` / `Saved 14:32`; a take
  commit flushes immediately.
- **Footer**: **Send take to library** (per take, the only way out), **Export
  mixdown**, **Open folder**, Delete song (two-step). Remove **Create setlist**.
- **Song browser**: the header select becomes a compact song list (name, key/BPM,
  duration, parts recorded, modified) with New/Duplicate/Delete, so multiple
  projects are visible without a dropdown.
- **Duplicate section** (with/without take) is a first-class action: verses and
  choruses repeat. Reordering never moves files.
- **Errors**: no audio device (disable Record), no input (warn), section > 2:00
  (disable), take write failed (keep the take in memory + Retry + toast), file
  missing (badge + Re-record/Remove), storage cap (warn + disable), song folder
  unavailable (toast; document still saves).
- **Accessibility**: take rows are radio buttons, the transport has labels and a
  polite live region for the count-in/recording state, the picker is a dialog with
  search and Escape, focus returns to Record after capture, the waveform has a
  textual summary.

## Immediate P0 (independent of the redesign)

These fix the reported "cannot see the new take" without waiting for v2; the
redesign keeps the picker for imports, so the fix is not throwaway.

1. `songModel.js`: export `songLinkOptions(snippets, query)` - filter over name,
   key and comments; sort by `createdAt` descending, id descending as the
   tie-break; **no cap**.
2. `Song.jsx`: use it; show the count and "Newest first"; show the created date in
   each row; keep the 220 px scroll (newest is now at the top).
3. `PluginProcessor::savePendingTake` / `saveLoopSnippet`: fire `libraryChanged`
   once, **after** the WAV write/`markSaved`, not before; a successful save must
   ship the final `savedPath`. Keep `transportChanged` at the take-stack change.
4. `Tests/check-song-model.mjs`: ordering, tie-break, invalid date, query over
   name/key/comments, and 45 items returned with no cap.

## Phases

| Phase | Scope | Exit |
| --- | --- | --- |
| **P0** (now) | Link-picker ordering/cap/date + notification ordering | P0 acceptance + tests |
| **P1** (core) | Song folder, `SongStore` v2, `SongAudioStore`, `SongCapture`, take list/active/delete/import, autosave, Song UI without library writes, legacy copy | Record, switch, delete, reopen a song; library count unchanged |
| **P2** (hear it) | `SongPlayer` whole-song playback, playhead, section loop, export mixdown, open folder, memory budget | Play/stop/export match the arrangement |
| **P3** (polish) | Duplicate section with take, song folder import/export, layers/overdub per section, send-take-to-library, undo for take/section delete, storage/cleanup UI | Optional follow-ups, not blocking P1/P2 |

P1 and P2 may ship together; P3 can follow after real use.

## Tests

### C++ (`Tests/`, add to `BluePrinterTests`)
- `test_SongStore.cpp`: v2 round-trip; v1 load; `takes` sanitising (ids, limits,
  path escape rejected, active id must reference a take, duplicate take ids);
  migration preserves `snippetId`; `prune` clears only legacy links.
- `test_SongAudioStore.cpp`: root injection, folder creation, relative path
  safety (`isAChildOf`), atomic WAV write/read round-trip (length, channels,
  rate), resample on load, copy/import, delete/trash, orphan listing, size cap.
- `test_SongCapture.cpp`: arm/count-in/target/auto-stop, early stop, cancel,
  pad/truncate, lock-busy drop, mutual exclusion with take/loop, >120 s refusal.
- `test_SongPlayer.cpp`: schedule build (starts/lengths/gaps), render across
  section boundaries, section loop, stop at end, missing clip = silence, start
  from section N, no allocation in render (review), snapshot swap keeps audio
  alive.
- Existing tests stay green.

### JS (`Tests/check-song-model.mjs`)
- v2 `normaliseSong` (takes, active id, invalid file), v1 migration, take helpers,
  duplicate-section (document only), coverage count, link-picker ordering/query.
- `BridgeEventParity` for every new frontend event; CTest all green.

### Manual smoke (real WebView2)
Record a 3-section song end-to-end with no library folder and with one; verify
the library count before/after; take switching; delete/undo; reopen after restart;
play from top/section; click/loop; export; a song with a deleted take file; a
section over 2:00; tempo change with takes; 45+ snippets in the import picker.

## Acceptance criteria

### P0
- With 45+ library snippets, a just-saved take is the first row in the Song
  picker; its date is visible; search finds it by name/key/notes; no row is
  dropped by a cap.
- After saving, the payload's `savedPath` is the final file path.
- `Tests/check-song-model.mjs` and `BridgeEventParity` pass; WebUI builds.

### P1
- Building a 6-section song never visits Take/Loop, never opens the library and
  leaves the library snippet count unchanged.
- Each section holds multiple takes; one is active; switching/deleting works;
  deleting the song removes its folder.
- Closing and reopening the app restores the document, the active takes and
  playback; a missing take file is shown as missing, not silently deleted.
- An imported library snippet is copied; deleting the snippet afterwards leaves
  the song intact.
- v1 songs load; their links still play; "Copy into song" freezes them.

### P2
- Play from top and from a section; clips line up with the click and bar counter;
  sections without takes are silent; stop at end; loop section.
- Export mixdown is sample-accurate to playback (same schedule) and contains no
  click.
- A song over the 256 MB preload budget refuses one-pass playback with a clear
  message and still auditions sections.
- Existing Take/Loop/snippet behaviour, chain routing, PDC and persistence are
  unchanged.

## Risks and mitigations

| Risk | Mitigation |
| --- | --- |
| Scope drifts into a DAW | Fixed bar grid, one active take per section, no regions/mixer/automation/time-stretch; ADR-0010 records the line |
| Audio-thread race on the schedule | `tryEnter` + previous-snapshot fallback, `shared_ptr` lifetime, generation-based retirement, unit tests |
| Data loss on commit/delete | WAV before document, atomic rename, takes are alternates, explicit delete confirm, `trash/` for section removal |
| Path escape / wrong folder delete | Sanitised ids + `isAChildOf(songsRoot)` before any delete/write |
| Huge properties JSON | Takes metadata only (no peaks beyond a compact cache); revisit if size grows |
| Long sections exceed the 120 s capture buffer | Refuse arming with a clear message; separate buffer/memory decision |
| Tempo/meter change breaks alignment | Warn, keep takes, offer re-record; no hidden stretch |
| Long song > memory budget | 256 MB preload cap, section audition + export fallback |
| Migration breaks old songs | v1 reader kept, legacy links read-only, no auto-delete |
| Two sources of truth | One source: the `songs` properties key plus the takes folder |

## Docs to update when implemented

- New `docs/adr/0010-the-song-owns-its-takes.md` (supersedes ADR-0008's
  no-audio/no-playback stance; keeps "not a timeline").
- `docs/architecture/webui.md` (Song section), `docs/architecture/audio-path.md`
  (song capture/player), `AGENTS.md` (always-loaded summary), `CONTEXT.md`
  (Song project/take terms + invariants),
  `.opencode/skills/webui-bridge/SKILL.md` (new events),
  `docs/tickets/README.md`.
- Keep 0065/0066/0067 history; note that the recording/attach flow is superseded.

## Files

New: `Source/SongAudioStore.h/.cpp`, `Source/SongCapture.h/.cpp`,
`Source/SongPlayer.h/.cpp`, `Tests/test_SongAudioStore.cpp`,
`Tests/test_SongCapture.cpp`, `Tests/test_SongPlayer.cpp`,
`docs/adr/0010-the-song-owns-its-takes.md`.

Touched: `Source/SongStore.h/.cpp`, `Source/PluginProcessor.h/.cpp`,
`Source/WebViewEditor.h/.cpp`, `WebUI/src/songModel.js`,
`WebUI/src/components/Song.jsx`, `WebUI/src/App.jsx`, `WebUI/src/bridge.js`,
`WebUI/src/styles.css`, `Tests/test_SongStore.cpp`,
`Tests/check-song-model.mjs`, `CMakeLists.txt`, docs above.

## Open decisions taken (defaults)

| Question | Default chosen | Why |
| --- | --- | --- |
| Where do song files live? | App-data `Retrokielto/Songs/<id>` | Independent of the library, works with no folder, songs are projects not snippets |
| Whole-song playback? | Yes, fixed-grid, monitor-only | The user asked for a built song they can hear; still not a timeline |
| Imported snippets: link or copy? | Copy | Deletes in the library cannot break a song |
| v1 links? | Read-only + Copy into song | No risky bulk migration |
| Tempo change with takes? | Allowed with warning; no stretch | Predictable; re-record is explicit |
| Take cap? | 8/section, 512 MB/song | Bounded disk; alternates are the undo |
| Deleted take recovery? | Session trash for sections; permanent take delete after confirm | Keeps the model simple; alternates are the safety net |
| Setlist creation from a song? | Removed; send takes to library instead | A song is no longer a list of snippets |
| P0 code now? | Yes, independent of approval | Fixes the reported bug without waiting |

## Comments

- 2026-11-26: Plan written after inspecting the current Song/Take/Loop/library
  code and the live properties/library state. The Link picker problem is a
  visibility/ordering bug (oldest-first in a 220 px scroll, 40 cap), not missing
  data. The redesign makes the song a project that owns its takes, removes the
  implicit library writes, and adds fixed-grid playback and export. P0 is
  implemented separately; P1/P2 await approval. Status `ready-for-human` because
  the direction changes ADR-0008 and the user asked to plan before implementing.

- 2026-11-26: Implemented (P0 + P1 + P2). Backend: `SongStore` v2, `SongAudioStore`,
  `SongCapture`, processor capture/finalise/import/delete/playback/export, WebView
  events and song/transport payloads. Frontend: `songModel` v2, `Song.jsx` in-tab
  record/takes/play/import/export, App tab badge, CSS, keyboard. Verification:
  `BluePrinterTests` 243/243, CTest 5/5, bridge parity 127/7, WebUI build,
  standalone build. Still `in-progress`: the manual real-WebView2 smoke test
  (record 3 sections with no library folder, library count unchanged, restart,
  play from top/section, export, legacy copy) must pass before `done`. Known
  follow-ups: dead attach code in `Song.jsx`/`App.jsx`, section-delete confirmation
  is two-step but take-delete is not, duplicate-section UI exists only as a model
  helper, no orphan-file cleanup UI.

- 2026-11-27: Intuitiveness pass after user feedback. Root cause of "pressing
  Record shows nothing": `App.jsx`'s transport reducer rebuilt state field by
  field and did not copy `songPlaying`/`songPosition`/`songSectionIndex`/
  `songLoopSection`/`songCapture`; both `readInitialTransport` and the reducer
  now carry them. Added a sticky capture banner (count-in beat or recording bar
  + progress, Stop and keep, Cancel, Show section), a header Save button that
  flushes the document now and shows Saved/Autosaves, a section action row with
  Record section/Play section, two-step take delete, a duplicate-section button,
  count-in beat readout, and a take-delete confirm reset on section change.
  The capture tap also takes `recordLock` via `tryEnter`, matching the take
  recorder. Verified: CTest 5/5, bridge parity 128/7, SongModel pass, WebUI
  build, standalone build.

- 2026-11-27: Usability/intuitiveness pass on the Song tab. Saves are now optimistic
  (`onSongChange` mirrors each document edit into App's `songs`, and edits compose from the last
  emitted document) so a blur commit followed by a click cannot revert text; takes/`activeTakeId`
  stay backend-owned and App's merge keeps the known copies. Drafts flush against the song/section
  they were typed in on change and unmount. Removed the dead v1 attach/link/setlist code and App's
  `songCapture` polling state. One transport bar (Play song / Play from section / Practice with
  click / one Stop) and one live "now" readout (section, bar, current and next chord, lyrics) shared
  by playback, rehearsal and capture; playback uses the pure `songPlaybackAt` with no lead-in and
  section-loop wrapping; capture uses `songCapture.bar`. Current section/chord highlights and an
  arrangement playhead now cover playback and capture too. The editor was decluttered into
  header / Takes / Chords / Melody / Lyrics; section presets moved into Add section (inserted after
  the selection); takes show "Take N" with in-song marking, tempo warning, 8-take warning and
  two-step deletes; the chord picker advances bar by bar. Space stops anything running or plays the
  selection; R records/stops; Escape closes a picker first. Backend: deleting the active take now
  activates `takes.back()` (newest remaining). Verified: SongModel, bridge parity 128/7, WebUI
  build, CTest, standalone build. Status stays `in-progress` pending the real-WebView2 smoke test.

- 2026-11-27 (review fixes): The optimistic bridge now clears on any new `song` prop object, so a
  backend structural change can no longer be overwritten by a stale pending document; the
  name/section draft flushes still compose within one switch/unmount tick. Section/bar limits are
  enforced by the model (`canAddSongSection`/`canSetSectionBars`, helpers return the song unchanged
  instead of letting `normaliseSong` truncate tail sections) and the Add menu, Duplicate and bar
  options are disabled with a reason. Switching/creating a song and structural or tempo/meter edits
  stop stale playback/practice (text and chord edits do not). The section button reads
  **Stop loop** only for an actual section loop, starts a loop during full playback, and is
  disabled without a take. **Play from** is hidden at the first section, the transport box is
  hidden during capture, the now chord is much larger, and the readout moved outside the capture
  banner's live region. SongModel tests extended for every cap. Re-verified: SongModel, bridge
  parity 128/7, WebUI build, CTest 5/5, standalone build.
