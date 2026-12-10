# The song owns its takes

The Song tab started (0065) as a planner that linked one library snippet per
section. Building a song therefore created a library snippet for every part,
and a song was only a set of links: deleting a snippet broke it, there were no
alternate takes, and there was no way to hear the arrangement.

0068 changes the ownership. A song is a project. Recording a section writes a
24-bit WAV into the song's own folder under
`userApplicationDataDirectory/Retrokielto/Songs/<songId>/takes/`, and the song
document owns the take metadata. The library remains the place for standalone
recordings; importing one copies it into the project. A section keeps several
takes with one active take, and the document autosaves (the existing `songs`
properties key). No `Save & attach` step exists, and
the Song tab never creates a library snippet implicitly.

## What stays out

The song is still not a timeline, and 0068 does not make it a DAW:

- sections are fixed bar lengths on one grid; there is no per-bar audio
  placement, no region editing and no comping lane;
- one active take per section; alternates are takes, not lanes;
- no mixer, automation, time-stretch or arbitrary file import;
- playback is a pre-rendered fixed-grid monitor mix of the active takes, with
  the click on top; the capture bus never contains it. A song over the 256 MB
  playback budget falls back to section audition and export.

## Capture and playback

`SongCapture` is a dedicated fixed-length capture that shares the processor's
`recordBuffer` and `recordLock` with the take recorder and the looper but owns
its own state, so a song take never rewrites the looper's loop. Count-in,
host-latency skip, auto-stop and early stop match the loop capture geometry.
Finalising copies the buffer on the message thread, pads/truncates to the
section grid, writes the WAV, adds the take and flushes the document.

`SongPlayer` is not a streaming sequencer: when playback starts, the active
takes are loaded (resampled to the session rate) into one pre-rendered monitor
buffer on the message thread. Playback renders that buffer, optionally loops
the selected section, and never adds to `recordingMixBuffer`. The same buffer
is the export source, so a mixdown matches what was heard.

## Consequences

- The library is not polluted by song parts; the only path from a take to the
  library is an explicit export.
- Deleting or moving a library snippet cannot break a song. v1 `snippetId`
  links stay read-only as "Library take" and can be copied into the project.
- Structural deletes are explicit bridge events; `saveSong` only edits the
  document, so a name/chord save can never orphan audio. Removed section audio
  moves to the song's `trash/` folder; deleting the song removes the folder.
- Song audio lives in app data, independently of the library folder, so song
  recording works with no library folder set.
- The 120 s shared capture buffer bounds a section at the current tempo; the
  Record button refuses longer sections with a clear message.
- ADR-0008 ("the song builder is a plan") is superseded on audio ownership and
  playback; its "not a timeline" boundary remains.