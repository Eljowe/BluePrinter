import { useEffect, useMemo, useRef, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { buildChordCatalog } from "../chords";
import { rootName, rootNames } from "../utils";
import {
  MAX_TAKES,
  SECTION_BARS,
  SECTION_PRESETS,
  SONG_LIMITS,
  SONG_TEMPLATES,
  barSamples,
  canAddSongSection,
  canSetSectionBars,
  chartText,
  chordAtBar,
  chordTemplates,
  clearChordAtBar,
  createSong,
  duplicateSection,
  formatSongDuration,
  insertSectionFromPreset,
  moveSection,
  nextChordAfter,
  normaliseSong,
  rehearsalAt,
  rehearsalStartSample,
  sectionStartBar,
  sectionTone,
  setChordAtBar,
  setSectionBars,
  songLinkOptions,
  songPlaybackAt,
  songTakeCoverage,
  songDurationSeconds,
  suggestChords,
  takeDurationSeconds,
  takeLabel,
  totalBars,
  updateSection,
} from "../songModel";

const CHORD_ROWS = 8;
const NAME_DEBOUNCE_MS = 400;
// Session-only rehearsal start (0066): the Song tab unmounts when the user
// switches to Take/Loop, and the run keeps going, so the absolute metronome
// sample a run began at is kept in sessionStorage and restored on remount.
const PRACTICE_START_KEY = "bp:practiceStart";
// The Add section menu offers the named plans plus a blank 8-bar section.
const SECTION_PRESET_OPTIONS = [...SECTION_PRESETS, { id: "blank", name: "Blank", bars: 8 }];

function readStoredPracticeStart() {
  try {
    const value = Number(window.sessionStorage.getItem(PRACTICE_START_KEY));
    return Number.isFinite(value) && value >= 0 ? value : 0;
  } catch {
    return 0;
  }
}

function storePracticeStart(value) {
  try {
    window.sessionStorage.setItem(PRACTICE_START_KEY, String(Math.max(0, Number(value) || 0)));
  } catch {
    /* storage unavailable — the state still works for this mount */
  }
}

function isEditable(element) {
  if (!element) return false;
  const tag = element.tagName;
  return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || element.isContentEditable;
}

function isControl(element) {
  return Boolean(element && element.closest
    && element.closest("button, a, [role='button'], [role='tab'], [role='switch'], [role='slider']"));
}

// Created date shown in the import picker (0068 P0). An invalid date is
// dropped rather than rendered as "Invalid Date".
function snippetDateLabel(snippet) {
  const ms = Date.parse(String(snippet?.createdAt ?? ""));
  return Number.isFinite(ms) ? new Date(ms).toLocaleDateString() : "";
}

function takeDateLabel(take) {
  const ms = Date.parse(String(take?.createdAt ?? ""));
  return Number.isFinite(ms) ? new Date(ms).toLocaleString() : "";
}

function keyLabel(song) {
  return song ? `${rootName(song.keyRoot, song.keyScale)} ${song.keyScale}` : "";
}

// The one live "now" readout: playback, rehearsal and in-tab recording all
// pass the same shape here, so the player sees the section, bar, current and
// next chord and the lyrics in one place.
function NowReadout({ now }) {
  if (!now?.section) return null;
  const countin = now.phase === "countin";
  return (
    <div className={`song-now is-${now.mode}`} role="group" aria-label="Current song position">
      <div className="song-now-where">
        <span className="song-now-section">{now.section.name}</span>
        <span className="song-now-bar">
          bar {now.barInSection + 1} / {now.section.bars}
          {countin ? ` · count-in · beat ${now.countInBeat} / ${now.beatsInBar}` : ""}
        </span>
      </div>
      <div className="song-now-chord">
        <span className="song-now-label">Now</span>
        <strong>{now.chord ? now.chord.symbol : "—"}</strong>
        {now.chord?.name ? <span className="song-now-chord-name">{now.chord.name}</span> : null}
      </div>
      <div className="song-now-next">
        <span className="song-now-label">Next</span>
        <span>{now.nextChord ? now.nextChord.symbol : "—"}</span>
        {now.nextChord && now.nextChord.sectionIndex !== now.sectionIndex ? (
          <span className="song-now-chord-name">{now.nextChord.sectionName}</span>
        ) : null}
      </div>
      {now.section.lyrics ? <div className="song-now-lyrics">{now.section.lyrics}</div> : null}
    </div>
  );
}

// Song builder (0065) + song project (0068): a planner that owns its takes.
// Document edits are emitted through frontendSaveSong and mirrored into App's
// `songs` state immediately (onSongChange), so a save built by the next click
// composes with the last edit instead of reverting it. Takes and activeTakeId
// stay backend-owned; App's optimistic merge keeps them from the current state.
export function Song({
  songs = [],
  snippets = [],
  transport = {},
  activeSongId = null,
  onActiveSongChange,
  onSongChange,
}) {
  const song = songs.find((entry) => entry.id === activeSongId) ?? songs[0] ?? null;
  const snippetMap = useMemo(
    () => new Map(snippets.map((snippet) => [Number(snippet.id), snippet])),
    [snippets],
  );

  const [selectedSectionId, setSelectedSectionId] = useState(null);
  const [nameDraft, setNameDraft] = useState(song?.name ?? "");
  const [sectionNameDraft, setSectionNameDraft] = useState("");
  const [ideaDraft, setIdeaDraft] = useState("");
  const [lyricsDraft, setLyricsDraft] = useState("");
  const [templateOpen, setTemplateOpen] = useState(false);
  const [addOpen, setAddOpen] = useState(false);
  const [fillOpen, setFillOpen] = useState(false);
  const [chordPicker, setChordPicker] = useState(null); // { sectionId, bar }
  const [linkOpen, setLinkOpen] = useState(false);
  const [linkQuery, setLinkQuery] = useState("");
  const [deleteConfirm, setDeleteConfirm] = useState(false);
  const [deleteSectionConfirm, setDeleteSectionConfirm] = useState(null);
  const [deleteTakeConfirm, setDeleteTakeConfirm] = useState(null);
  const [copied, setCopied] = useState(false);
  const [savePulse, setSavePulse] = useState(false);
  const [dismissedError, setDismissedError] = useState("");

  const songRef = useRef(song);
  songRef.current = song;
  const songsRef = useRef(songs);
  songsRef.current = songs;
  const transportRef = useRef(transport);
  transportRef.current = transport;
  const onSongChangeRef = useRef(onSongChange);
  onSongChangeRef.current = onSongChange;
  // The latest document we have emitted optimistically. Every save also calls
  // App's onSongChange, so the next render's `song` object already contains
  // it: the bridge only has to survive until that render. Clearing it on any
  // new prop object identity means a later backend change in the echo (a
  // section deleted, a take added/removed) can never be overwritten by a stale
  // pending document on the next save.
  const pendingSongRef = useRef(null);
  const lastSongPropRef = useRef(null);
  if (lastSongPropRef.current !== song) {
    lastSongPropRef.current = song;
    pendingSongRef.current = null;
  }

  const nameTimer = useRef(null);
  const savePulseTimer = useRef(null);
  const nameDraftRef = useRef({ songId: song?.id ?? null, value: song?.name ?? "" });
  const draftsRef = useRef({ songId: null, sectionId: null, name: "", idea: "", lyrics: "" });

  const section = song?.sections.find((entry) => entry.id === selectedSectionId)
    ?? song?.sections[0]
    ?? null;
  const sectionId = section?.id ?? null;
  const selectedIndex = song
    ? Math.max(0, song.sections.findIndex((entry) => entry.id === sectionId))
    : 0;
  const songCapture = transport.songCapture ?? null;
  const capturePhase = songCapture?.phase ?? "idle";
  const captureBar = Number(songCapture?.bar ?? 0);
  const captureSong = songCapture?.active
    ? songs.find((entry) => entry.id === songCapture.songId) ?? null
    : null;
  const captureSection = captureSong?.sections.find((entry) => entry.id === songCapture.sectionId)
    ?? null;
  const songCaptureHere = Boolean(songCapture?.active && songCapture.songId === song?.id);
  const capturing = Boolean(songCapture?.active
    || transport.recording || transport.preRollActive
    || transport.looperRecording || transport.looperPreRoll);
  const songCoverage = songTakeCoverage(song);
  const hasTakes = songCoverage.withTakes > 0;
  const clickOn = transport.metronomeEnabled !== false;
  const countInBeats = Math.max(0, Number(transport.countInBeats ?? 0));

  const practiceRunning = Boolean(transport.practiceRunning);
  const practicePosition = Number(transport.practicePosition ?? 0);
  const barLength = barSamples(
    song?.bpm,
    { numerator: song?.numerator, denominator: song?.denominator },
    Number(transport.recordingSampleRate ?? 0),
  );
  const sectionSeconds = barLength > 0 && Number(transport.recordingSampleRate) > 0
    ? (barLength * Number(section?.bars ?? 0)) / Number(transport.recordingSampleRate)
    : 0;
  const sectionTooLong = sectionSeconds > 120;

  // One full bar of lead-in when the take count-in is on, so the song starts
  // on the next downbeat and the meter accents stay aligned.
  const leadInSamples = countInBeats > 0 ? barLength : 0;
  const [practiceStart, setPracticeStart] = useState(readStoredPracticeStart);
  const rehearsal = useMemo(
    () => (song
      ? rehearsalAt(song, practicePosition, {
        startSample: practiceStart,
        leadInSamples,
        barSamples: barLength,
      })
      : { phase: "idle" }),
    [song, practicePosition, practiceStart, leadInSamples, barLength],
  );
  const canRehearse = Boolean(song && song.sections.length > 0 && barLength > 0 && !capturing);

  // The single live position used by playback, rehearsal and capture. The
  // playback branch reuses the rehearsal bar math with no lead-in; a section
  // loop wraps inside the playing section, and the next chord looks into the
  // following sections.
  const now = useMemo(() => {
    if (!song) return null;
    const bars = Math.max(1, totalBars(song));
    const beatsInBar = Math.max(1, Number(song.numerator) || 4);

    if (songCapture?.active && songCapture.songId === song.id) {
      const index = song.sections.findIndex((entry) => entry.id === songCapture.sectionId);
      const captured = index >= 0 ? song.sections[index] : null;
      if (!captured) return null;
      const countin = capturePhase === "countin";
      const bar = countin
        ? 0
        : Math.min((captured.bars || 1) - 1, Math.max(0, captureBar));
      const firstBar = sectionStartBar(song, index);
      return {
        mode: "capture",
        phase: countin ? "countin" : "recording",
        section: captured,
        sectionIndex: index,
        barInSection: bar,
        barInSong: firstBar + bar,
        chord: chordAtBar(captured, bar),
        nextChord: nextChordAfter(song, index, bar),
        countInBeat: Math.max(1, Number(songCapture.countInBeat ?? 1)),
        beatsInBar,
        barFraction: 0,
        progress: Math.min(1, (firstBar + bar) / bars),
      };
    }

    if (practiceRunning && rehearsal.phase !== "idle") {
      const index = Math.max(0, Math.min(song.sections.length - 1, rehearsal.sectionIndex));
      const current = song.sections[index];
      const countin = rehearsal.phase === "countin";
      const bar = countin ? 0 : Math.max(0, rehearsal.barInSection);
      const barFraction = !countin && rehearsal.phase === "playing" && barLength > 0
        ? ((Math.max(0, practicePosition - practiceStart - leadInSamples) / barLength) % 1)
        : 0;
      return {
        mode: "practice",
        phase: rehearsal.phase,
        section: current,
        sectionIndex: index,
        barInSection: bar,
        barInSong: rehearsal.barInSong,
        chord: countin ? chordAtBar(current, 0) : rehearsal.chord,
        nextChord: nextChordAfter(song, index, bar),
        countInBeat: Math.max(1, Number(rehearsal.countInBeat ?? 1)),
        beatsInBar,
        barFraction,
        progress: Math.min(1, (rehearsal.barInSong + barFraction) / bars),
      };
    }

    if (transport.songPlaying) {
      const at = songPlaybackAt(song, transport.songPosition, {
        barSamples: barLength,
        loopSection: transport.songLoopSection,
      });
      if (at.phase === "idle") return null;
      const index = Math.max(0, Math.min(song.sections.length - 1,
        Number.isFinite(Number(at.sectionIndex)) ? Number(at.sectionIndex) : 0));
      const current = song.sections[index];
      return {
        mode: "playback",
        // "done" arrives for one push before the backend's stop lands; keep
        // naming the last bar instead of blanking the readout.
        phase: at.phase === "done" ? "playing" : at.phase,
        section: current,
        sectionIndex: index,
        barInSection: Math.max(0, Number(at.barInSection) || 0),
        barInSong: Math.max(0, Number(at.barInSong) || 0),
        chord: at.chord ?? chordAtBar(current, at.barInSection ?? 0),
        nextChord: at.nextChord ?? nextChordAfter(song, index, at.barInSection ?? 0),
        countInBeat: 1,
        beatsInBar,
        barFraction: Number(at.barFraction) || 0,
        progress: at.phase === "done" ? 1 : Number(at.progress) || 0,
      };
    }

    return null;
  }, [song, songCapture, capturePhase, captureBar, practiceRunning, rehearsal,
      practicePosition, practiceStart, leadInSamples, barLength,
      transport.songPlaying, transport.songPosition, transport.songLoopSection]);

  const currentSectionIndex = now ? now.sectionIndex : -1;
  const currentChordBar = now ? (now.phase === "countin" ? 0 : now.barInSection) : -1;
  const playheadPercent = now ? Math.round(Math.min(1, Math.max(0, now.progress)) * 100) : null;
  const loopingThisSection = Boolean(transport.songPlaying && transport.songLoopSection);

  // The backend mix and this readout belong to the song as it was when Play
  // was pressed. Any plan change that invalidates that snapshot (switching or
  // creating a song, section order/count/bars, tempo/meter) stops the running
  // transports first. Text and chord edits deliberately leave playback alone.
  const stopPlanPlayback = () => {
    const current = transportRef.current;
    if (current.songPlaying) emit(FRONTEND_EVENTS.stopSong);
    if (current.practiceRunning) emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: false });
  };

  // --- Document saves -----------------------------------------------------

  // Last emitted document for this song; edits compose from it so a click
  // after a blur cannot rebuild a stale document.
  const workingSong = () => {
    const pending = pendingSongRef.current;
    return pending && pending.id === song?.id ? pending : song;
  };

  const emitSave = (next) => {
    if (!next) return;
    const normalised = normaliseSong(next);
    if (!normalised) return;
    pendingSongRef.current = normalised;
    onSongChangeRef.current?.(normalised);
    emit(FRONTEND_EVENTS.saveSong, { song: normalised });
  };

  // Commit a name draft against the song it was typed in, never the song that
  // happens to be active now.
  const commitName = (draft) => {
    if (!draft?.songId) return;
    const pending = pendingSongRef.current;
    const target = pending && pending.id === draft.songId
      ? pending
      : songsRef.current.find((entry) => entry.id === draft.songId) ?? null;
    const trimmed = String(draft.value ?? "").trim().slice(0, 80);
    if (!target || !trimmed || trimmed === target.name) return;
    emitSave({ ...target, name: trimmed });
  };

  const flushNameDraft = () => {
    if (nameTimer.current) {
      clearTimeout(nameTimer.current);
      nameTimer.current = null;
    }
    commitName(nameDraftRef.current);
  };

  // Commit the section drafts against the section they were typed in. Used
  // when the selection/song changes and on unmount, so text still inside a
  // focused field (switching to Take/Loop blurs without a React blur event on
  // some paths) is never lost. A draft is dropped when its section or song is
  // gone rather than written somewhere else.
  const commitDrafts = (drafts) => {
    if (!drafts?.songId || !drafts?.sectionId) return;
    const pending = pendingSongRef.current;
    const targetSong = pending && pending.id === drafts.songId
      ? pending
      : songsRef.current.find((entry) => entry.id === drafts.songId) ?? null;
    const targetSection = targetSong?.sections.find((entry) => entry.id === drafts.sectionId);
    if (!targetSong || !targetSection) return;

    let next = targetSong;
    let changed = false;
    const name = String(drafts.name ?? "").trim().slice(0, 40);
    if (name && name !== targetSection.name) {
      next = updateSection(next, targetSection.id, { name });
      changed = true;
    }
    const idea = String(drafts.idea ?? "").trim().slice(0, 200);
    if (idea !== targetSection.idea) {
      next = updateSection(next, targetSection.id, { idea });
      changed = true;
    }
    const lyrics = String(drafts.lyrics ?? "").trim().slice(0, 2000);
    if (lyrics !== targetSection.lyrics) {
      next = updateSection(next, targetSection.id, { lyrics });
      changed = true;
    }
    if (changed) emitSave(next);
  };

  // Mirror the live drafts into the ref used by the change/unmount flushes.
  draftsRef.current = {
    ...draftsRef.current,
    name: sectionNameDraft,
    idea: ideaDraft,
    lyrics: lyricsDraft,
  };

  // Keep the selection valid as songs/sections change (create, delete,
  // reorder) without stealing a deliberate choice. The optimistic save means
  // a just-added section is already in the props before the selection lands,
  // so no "prefer" bookkeeping is needed.
  useEffect(() => {
    if (!song) {
      if (selectedSectionId !== null) setSelectedSectionId(null);
      return;
    }
    if (!song.sections.some((entry) => entry.id === selectedSectionId))
      setSelectedSectionId(song.sections[0]?.id ?? null);
  }, [song, selectedSectionId]);

  // Follow the active song by id, committing a pending name to the song it
  // belongs to first.
  useEffect(() => {
    const previous = nameDraftRef.current;
    if (previous.songId && previous.songId !== (song?.id ?? null)) {
      clearTimeout(nameTimer.current);
      nameTimer.current = null;
      commitName(previous);
    }
    clearTimeout(nameTimer.current);
    nameTimer.current = null;
    const name = song?.name ?? "";
    nameDraftRef.current = { songId: song?.id ?? null, value: name };
    setNameDraft(name);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [song?.id]);

  // Flush drafts when the section or song changes, then load the new ones.
  // The commit happens before the reset below, so the old values are written
  // against their own section/song.
  useEffect(() => {
    const previous = draftsRef.current;
    if (previous.songId && previous.sectionId
        && (previous.songId !== song?.id || previous.sectionId !== sectionId)) {
      commitDrafts(previous);
    }
    draftsRef.current = {
      songId: song?.id ?? null,
      sectionId: sectionId ?? null,
      name: section?.name ?? "",
      idea: section?.idea ?? "",
      lyrics: section?.lyrics ?? "",
    };
    setSectionNameDraft(section?.name ?? "");
    setIdeaDraft(section?.idea ?? "");
    setLyricsDraft(section?.lyrics ?? "");
    setChordPicker(null);
    setFillOpen(false);
    setLinkOpen(false);
    setLinkQuery("");
    setDeleteSectionConfirm(null);
    setDeleteTakeConfirm(null);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [song?.id, sectionId]);

  // Never lose a focused draft or a debounced name when switching tabs.
  useEffect(() => () => {
    commitDrafts(draftsRef.current);
    clearTimeout(nameTimer.current);
    commitName(nameDraftRef.current);
    window.clearTimeout(savePulseTimer.current);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  // Tempo sync, apply direction: once per active song id. The write-back
  // effect below is the other direction and never runs on the same tick.
  const appliedSongRef = useRef(null);
  const tempoSyncedRef = useRef(false);
  useEffect(() => {
    if (!song) {
      appliedSongRef.current = null;
      tempoSyncedRef.current = false;
      return;
    }
    if (appliedSongRef.current === song.id) return;
    appliedSongRef.current = song.id;
    tempoSyncedRef.current = false;

    const bpmMatches = Math.abs(Number(transport.bpm ?? 120) - Number(song.bpm)) <= 0.001;
    const meterMatches = Number(transport.timeSignatureNumerator ?? 4) === song.numerator
      && Number(transport.timeSignatureDenominator ?? 4) === song.denominator;

    if (!bpmMatches)
      emit(FRONTEND_EVENTS.setBpm, { bpm: song.bpm });
    if (!meterMatches) {
      emit(FRONTEND_EVENTS.setTimeSignature, {
        numerator: song.numerator,
        denominator: song.denominator,
      });
    }
    // Already in sync: arm the write direction immediately. Otherwise the
    // write-back effect arms on the transport push that matches the song.
    if (bpmMatches && meterMatches)
      tempoSyncedRef.current = true;
    // Only the song id is the trigger; the transport values are read at that
    // moment (a header edit afterwards is handled by the write-back below).
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [song?.id]);

  // Tempo sync, write direction: while the Song tab is mounted (i.e. active),
  // a header BPM/meter change updates the song after a quiet 400 ms. The
  // first matching transport push after a song switch arms the direction, so
  // the apply above can never be mistaken for a user edit.
  useEffect(() => {
    const current = songRef.current;
    if (!current) return undefined;

    const bpm = Number(transport.bpm ?? 120);
    const numerator = Number(transport.timeSignatureNumerator ?? 4);
    const denominator = Number(transport.timeSignatureDenominator ?? 4);
    const matches = Math.abs(bpm - Number(current.bpm)) < 0.001
      && numerator === current.numerator
      && denominator === current.denominator;

    if (!tempoSyncedRef.current) {
      if (matches) tempoSyncedRef.current = true;
      return undefined;
    }
    if (matches) return undefined;

    const timer = setTimeout(() => {
      const latest = workingSong();
      if (!latest) return;
      stopPlanPlayback();
      emitSave({ ...latest, bpm, numerator, denominator });
    }, 400);
    return () => clearTimeout(timer);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [transport.bpm, transport.timeSignatureNumerator, transport.timeSignatureDenominator, song?.id]);

  // The rehearsal stops itself at the end of the song: emit the stop exactly
  // once when the position crosses the last bar, never on every 30 Hz
  // snapshot. Any other phase re-arms it so a restart works.
  const rehearsalDoneRef = useRef(false);
  useEffect(() => {
    if (!practiceRunning || rehearsal.phase !== "done") {
      rehearsalDoneRef.current = false;
      return;
    }
    if (rehearsalDoneRef.current) return;
    rehearsalDoneRef.current = true;
    emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: false });
  }, [practiceRunning, rehearsal.phase]);

  // --- Actions ------------------------------------------------------------

  const startRehearsal = (sectionIndex) => {
    if (!song || !canRehearse) return;
    // The backend starts the click at the section's first bar; that bar is
    // the one-bar count-in, so the song starts on the next downbeat.
    const start = rehearsalStartSample(song, sectionIndex, barLength);
    setPracticeStart(start);
    storePracticeStart(start);
    emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: true, startSample: start });
  };

  const stopRehearsal = () => emit(FRONTEND_EVENTS.setPracticeRunning, { enabled: false });

  const stopCapture = () => {
    if (!songCapture?.active) return;
    if (songCapture.phase === "countin" || songCapture.preRoll)
      emit(FRONTEND_EVENTS.cancelSongCapture);
    else
      emit(FRONTEND_EVENTS.stopSongCapture);
  };

  // One Stop for whatever the Song tab has running. Returns false when
  // nothing was running, so Space can fall through to Play.
  const stopEverything = () => {
    if (songCapture?.active && songCapture.songId === song?.id) {
      stopCapture();
      return true;
    }
    if (transport.songPlaying) {
      emit(FRONTEND_EVENTS.stopSong);
      return true;
    }
    if (practiceRunning) {
      stopRehearsal();
      return true;
    }
    return false;
  };

  const playFrom = (sectionIndex) => {
    if (!song || capturing || song.sections.length === 0) return;
    emit(FRONTEND_EVENTS.playSong, {
      songId: song.id,
      fromSectionIndex: Math.max(0, Math.min(song.sections.length - 1, sectionIndex)),
      loopSection: false,
    });
  };

  const playSelectedSection = () => {
    if (!song || capturing) return;
    // "Stop loop" only stops a section loop; during full-song playback the
    // button starts the selected section's loop instead.
    if (transport.songPlaying && transport.songLoopSection) {
      emit(FRONTEND_EVENTS.stopSong);
      return;
    }
    emit(FRONTEND_EVENTS.playSong, {
      songId: song.id,
      fromSectionIndex: selectedIndex,
      loopSection: true,
    });
  };

  const recordThisSection = () => {
    if (!song || !section || capturing) return;
    emit(FRONTEND_EVENTS.startSongCapture, { songId: song.id, sectionId: section.id });
  };

  const selectTake = (take) => {
    if (!song || !section) return;
    setDeleteTakeConfirm(null);
    emit(FRONTEND_EVENTS.setSongTakeActive, {
      songId: song.id,
      sectionId: section.id,
      takeId: take.id,
    });
  };

  const deleteTake = (take) => {
    if (!song || !section) return;
    if (deleteTakeConfirm !== take.id) {
      setDeleteTakeConfirm(take.id);
      return;
    }
    emit(FRONTEND_EVENTS.deleteSongTake, {
      songId: song.id,
      sectionId: section.id,
      takeId: take.id,
    });
    setDeleteTakeConfirm(null);
  };

  const importSnippet = (snippet) => {
    if (!song || !section || !snippet) return;
    emit(FRONTEND_EVENTS.importSongTake, {
      songId: song.id,
      sectionId: section.id,
      snippetId: Number(snippet.id),
    });
    setLinkOpen(false);
    setLinkQuery("");
  };

  // Space stops whatever runs, else plays from the selected section; R
  // records the selected section (or stops a capture in this song). The App
  // handler ignores both in song mode. Editable targets and focused controls
  // keep their native activation.
  useEffect(() => {
    const onKeyDown = (event) => {
      if (event.defaultPrevented) return;
      if (event.metaKey || event.ctrlKey || event.altKey) return;

      if (event.key === "Escape") {
        if (templateOpen || addOpen || fillOpen || chordPicker || linkOpen) {
          event.preventDefault();
          setTemplateOpen(false);
          setAddOpen(false);
          setFillOpen(false);
          setChordPicker(null);
          setLinkOpen(false);
          setLinkQuery("");
          return;
        }
        if (isEditable(event.target) || isEditable(document.activeElement)) return;
        event.preventDefault();
        if (!stopEverything()) {
          // Preserve the shared Escape behaviour from the Song tab: a library
          // snippet or take review keeps playing behind this tab, so stop it
          // once nothing song-specific was running.
          if (Number(transport.playingSnippetId ?? -1) >= 0)
            emit(FRONTEND_EVENTS.stopPlayback);
          else if (transport.takePlaying)
            emit(FRONTEND_EVENTS.setTakePlayback, { enabled: false });
        }
        return;
      }

      if (isEditable(event.target) || isEditable(document.activeElement)) return;
      if (isControl(document.activeElement)) return;
      if (!song) return;

      if (event.key === " ") {
        event.preventDefault();
        if (!stopEverything()) playFrom(selectedIndex);
        return;
      }

      if (event.key.toLowerCase() === "r") {
        event.preventDefault();
        if (songCapture?.active && songCapture.songId === song.id) {
          stopCapture();
          return;
        }
        recordThisSection();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [song, selectedIndex, songCaptureHere, songCapture, capturing, practiceRunning,
      transport.songPlaying, transport.playingSnippetId, transport.takePlaying,
      templateOpen, addOpen, fillOpen, chordPicker, linkOpen]);

  // --- Name, sections and the footer -------------------------------------

  const handleNameChange = (value) => {
    setNameDraft(value);
    nameDraftRef.current = {
      songId: song?.id ?? null,
      value,
    };
    clearTimeout(nameTimer.current);
    nameTimer.current = setTimeout(() => {
      nameTimer.current = null;
      commitName(nameDraftRef.current);
    }, NAME_DEBOUNCE_MS);
  };

  const handleSongSelect = (id) => {
    flushNameDraft();
    commitDrafts(draftsRef.current);
    stopPlanPlayback();
    setDeleteConfirm(false);
    onActiveSongChange?.(id);
  };

  const createFromTemplate = (templateId) => {
    // Commit pending edits for the current song before switching away.
    flushNameDraft();
    commitDrafts(draftsRef.current);
    stopPlanPlayback();
    const template = SONG_TEMPLATES.find((entry) => entry.id === templateId);
    const next = createSong({
      name: templateId === "blank" ? "New song" : `${template?.name ?? "New"} song`,
      keyRoot: song?.keyRoot ?? 0,
      keyScale: song?.keyScale ?? "major",
      bpm: Number(transport.bpm) || 120,
      numerator: Number(transport.timeSignatureNumerator) || 4,
      denominator: Number(transport.timeSignatureDenominator) || 4,
      template: templateId,
    });
    emitSave(next);
    setTemplateOpen(false);
    setDeleteConfirm(false);
    setSelectedSectionId(next.sections[0]?.id ?? null);
    onActiveSongChange?.(next.id);
  };

  const addSectionFromPreset = (presetId) => {
    if (!song) return;
    const base = workingSong();
    const next = insertSectionFromPreset(base, presetId, section?.id ?? null);
    // At the cap the helper returns the original; do not select or save.
    if (next === base) return;
    const added = next.sections.find(
      (entry) => !base.sections.some((existing) => existing.id === entry.id),
    );
    stopPlanPlayback();
    emitSave(next);
    setAddOpen(false);
    setSelectedSectionId(added?.id ?? null);
  };

  const duplicateCurrentSection = () => {
    if (!song || !section) return;
    const base = workingSong();
    const next = duplicateSection(base, section.id);
    if (next === base) return;
    const copy = next.sections.find(
      (entry) => !base.sections.some((existing) => existing.id === entry.id),
    );
    stopPlanPlayback();
    emitSave(next);
    setSelectedSectionId(copy?.id ?? null);
  };

  const moveCurrentSection = (delta) => {
    if (!song || !section) return;
    const base = workingSong();
    const next = moveSection(base, section.id, delta);
    if (next === base) return;
    stopPlanPlayback();
    emitSave(next);
  };

  const changeSectionBars = (bars) => {
    if (!song || !section) return;
    const base = workingSong();
    const next = setSectionBars(base, section.id, bars);
    if (next === base) return;
    stopPlanPlayback();
    emitSave(next);
  };

  const removeCurrentSection = () => {
    if (!song || !section) return;
    if (deleteSectionConfirm !== section.id) {
      setDeleteSectionConfirm(section.id);
      return;
    }
    stopPlanPlayback();
    emit(FRONTEND_EVENTS.deleteSongSection, { songId: song.id, sectionId: section.id });
    setDeleteSectionConfirm(null);
  };

  const deleteSong = () => {
    if (!song) return;
    if (!deleteConfirm) {
      setDeleteConfirm(true);
      return;
    }
    stopPlanPlayback();
    emit(FRONTEND_EVENTS.deleteSong, { id: song.id });
    setDeleteConfirm(false);
  };

  const copyChart = async () => {
    if (!song || !navigator.clipboard?.writeText) return;
    try {
      await navigator.clipboard.writeText(chartText(song, snippets));
      setCopied(true);
      setTimeout(() => setCopied(false), 1500);
    } catch {
      /* clipboard unavailable — ignore */
    }
  };

  const saveSongNow = () => {
    if (!song) return;
    flushNameDraft();
    commitDrafts(draftsRef.current);
    emit(FRONTEND_EVENTS.saveSongNow, { songId: song.id });
    setSavePulse(true);
    window.clearTimeout(savePulseTimer.current);
    savePulseTimer.current = window.setTimeout(() => setSavePulse(false), 2000);
  };

  // --- Section drafts -----------------------------------------------------

  const commitSectionName = () => {
    if (!section) return;
    const trimmed = sectionNameDraft.trim().slice(0, 40);
    if (!trimmed || trimmed === section.name) {
      setSectionNameDraft(section.name);
      return;
    }
    emitSave(updateSection(workingSong(), section.id, { name: trimmed }));
  };

  const commitIdea = () => {
    if (!section) return;
    const trimmed = ideaDraft.trim().slice(0, 200);
    if (trimmed === section.idea) return;
    emitSave(updateSection(workingSong(), section.id, { idea: trimmed }));
  };

  // Lyrics keep their internal line breaks: only the ends are trimmed.
  const commitLyrics = () => {
    if (!section) return;
    const trimmed = lyricsDraft.trim().slice(0, 2000);
    if (trimmed === section.lyrics) return;
    emitSave(updateSection(workingSong(), section.id, { lyrics: trimmed }));
  };

  // --- Chords -------------------------------------------------------------

  const catalog = useMemo(
    () => (song ? buildChordCatalog(song.keyRoot, song.keyScale) : []),
    [song?.keyRoot, song?.keyScale],
  );
  const diatonicChords = catalog.filter((chord) => chord.group === "diatonic");
  const borrowedChords = catalog.filter((chord) => chord.group === "borrowed");
  const templates = song ? chordTemplates(song.keyScale) : [];
  const pickerChord = chordPicker && section
    ? section.chords.find((chord) => chord.bar === chordPicker.bar) ?? null
    : null;

  // Picking (or clearing) a chord advances the picker one bar and closes it
  // after the last bar, so a progression can be entered without reopening.
  const advanceChordPicker = (bar) => {
    if (!section) return;
    const nextBar = bar + 1;
    setChordPicker(nextBar < section.bars ? { sectionId: section.id, bar: nextBar } : null);
  };

  const chooseChord = (chord) => {
    if (!section || !chordPicker) return;
    const bar = chordPicker.bar;
    emitSave(setChordAtBar(workingSong(), section.id, bar, chord));
    advanceChordPicker(bar);
  };

  const clearChord = () => {
    if (!section || !chordPicker) return;
    const bar = chordPicker.bar;
    emitSave(clearChordAtBar(workingSong(), section.id, bar));
    advanceChordPicker(bar);
  };

  // --- Import and takes ---------------------------------------------------

  const linkOptions = useMemo(
    () => songLinkOptions(snippets, linkQuery),
    [snippets, linkQuery],
  );
  const sortedTakes = useMemo(() => {
    if (!section) return [];
    return [...section.takes].sort((a, b) => {
      const at = Date.parse(String(a.createdAt ?? "")) || 0;
      const bt = Date.parse(String(b.createdAt ?? "")) || 0;
      return (bt - at) || String(b.id).localeCompare(String(a.id));
    });
  }, [section?.takes]);

  const playHint = hasTakes
    ? clickOn
      ? "Active takes play in section order, with the click."
      : "The click is off — playback is silent between takes."
    : clickOn
      ? "No section has a take yet — playback will only sound the click."
      : "No section has a take yet — playback will be silent (click is off).";

  const sectionCapReached = (song?.sections.length ?? 0) >= SONG_LIMITS.maxSections;
  const addLimitReason = (bars) => sectionCapReached
    ? `The song already has ${SONG_LIMITS.maxSections} sections. Remove one before adding another.`
    : `Adding ${bars} bars would take the song past ${SONG_LIMITS.maxTotalBars} bars.`;
  const barsLimitReason = (barCount) =>
    `${barCount} bars would take the song past ${SONG_LIMITS.maxTotalBars} bars.`;

  if (!song) {
    return (
      <div className="song-builder song-empty">
        <div className="song-empty-card">
          <h3>Plan a song</h3>
          <p>
            A song holds ordered sections with chords and lyrics, plus takes recorded straight
            into the song. Start from a template:
          </p>
          <div className="song-empty-templates">
            {SONG_TEMPLATES.map((template) => (
              <button
                key={template.id}
                type="button"
                className="btn song-template-btn"
                onClick={() => createFromTemplate(template.id)}
              >
                <strong>{template.name}</strong>
                <span>{template.description}</span>
              </button>
            ))}
          </div>
        </div>
      </div>
    );
  }

  const takes = section?.takes ?? [];
  const takeCount = takes.length;

  return (
    <div className="song-builder">
      <div className="song-header">
        <label className="song-field">
          <span>Song</span>
          <select
            value={song.id}
            onChange={(event) => handleSongSelect(event.target.value)}
            aria-label="Active song"
          >
            {songs.map((entry) => (
              <option key={entry.id} value={entry.id}>{entry.name}</option>
            ))}
          </select>
        </label>

        <div className="song-new">
          <button
            type="button"
            className="btn btn-sm"
            onClick={() => setTemplateOpen((open) => !open)}
            aria-expanded={templateOpen}
            aria-haspopup="true"
          >
            New
          </button>
          {templateOpen ? (
            <div className="song-template-popover" role="group" aria-label="New song template">
              {SONG_TEMPLATES.map((template) => (
                <button
                  key={template.id}
                  type="button"
                  className="song-template-option"
                  onClick={() => createFromTemplate(template.id)}
                >
                  <strong>{template.name}</strong>
                  <span>{template.description}</span>
                </button>
              ))}
            </div>
          ) : null}
        </div>

        <label className="song-field song-name-field">
          <span>Name</span>
          <input
            type="text"
            value={nameDraft}
            maxLength={80}
            onChange={(event) => handleNameChange(event.target.value)}
            onKeyDown={(event) => {
              if (event.key !== "Enter") return;
              event.preventDefault();
              flushNameDraft();
            }}
            onBlur={() => {
              if (!nameDraft.trim()) {
                setNameDraft(song.name);
                nameDraftRef.current = { songId: song.id, value: song.name };
              }
            }}
            aria-label="Song name"
          />
        </label>

        <label className="song-field">
          <span>Key</span>
          <select
            value={song.keyRoot}
            onChange={(event) => emitSave({ ...workingSong(), keyRoot: Number(event.target.value) })}
            aria-label="Song key root"
            title="Changing the key does not transpose existing chords."
          >
            {rootNames(song.keyScale).map((name, index) => (
              <option key={name} value={index}>{name}</option>
            ))}
          </select>
        </label>

        <label className="song-field">
          <span>Scale</span>
          <select
            value={song.keyScale}
            onChange={(event) => emitSave({ ...workingSong(), keyScale: event.target.value })}
            aria-label="Song scale"
          >
            <option value="major">major</option>
            <option value="minor">minor</option>
          </select>
        </label>

        <span className="song-summary">
          {keyLabel(song)} · {Math.round(song.bpm)} BPM · {song.numerator}/{song.denominator}
          {" · "}{totalBars(song)} bars · ~{formatSongDuration(songDurationSeconds(song))}
          {" · "}{songCoverage.withTakes}/{songCoverage.sections} with takes
        </span>

        <button
          type="button"
          className={`btn btn-sm song-save ${savePulse ? "is-saved" : ""}`}
          onClick={saveSongNow}
          title="Save the song now. Takes save automatically when recording stops."
        >
          {savePulse ? "Saved" : "Save"}
        </button>
        <span className="song-save-hint">{savePulse ? "Saved just now" : "Autosaves"}</span>
        <span className="song-hint song-tempo-hint">
          Tempo and meter are changed in the sync strip.
        </span>
      </div>

      {transport.lastSaveError && transport.lastSaveError !== dismissedError ? (
        <div className="song-error" role="alert">
          <span>{transport.lastSaveError}</span>
          <button type="button" className="song-icon-btn" onClick={() => setDismissedError(transport.lastSaveError)} aria-label="Dismiss message">x</button>
        </div>
      ) : null}

      {songCapture?.active ? (
        <div className={`song-capture-banner ${capturePhase === "countin" ? "is-countin" : "is-recording"}`}>
          <div className="song-capture-live" role="status" aria-live="polite">
            <span className="song-capture-dot" aria-hidden="true" />
            <div className="song-capture-copy">
              <strong>{capturePhase === "countin" ? "Get ready" : "Recording"}</strong>
              <span>
                {captureSong && captureSong.id !== song.id ? `${captureSong.name} · ` : ""}
                {captureSection?.name ?? "Section"}
                {capturePhase === "countin"
                  ? ` · count-in ${Math.max(1, Number(songCapture.countInBeat ?? 1))} / ${Math.max(1, countInBeats)}`
                  : ` · bar ${captureBar + 1} / ${captureSection?.bars ?? "?"}`}
              </span>
            </div>
            <div className="song-capture-track" aria-hidden="true">
              <span style={{
                width: `${Math.round(
                  Math.min(1, capturePhase === "countin"
                    ? Math.max(1, Number(songCapture.countInBeat ?? 1)) / Math.max(1, countInBeats)
                    : (captureBar + 1) / Math.max(1, captureSection?.bars ?? 1)) * 100,
                )}%`,
              }} />
            </div>
          </div>
          <div className="song-capture-actions">
            {capturePhase === "countin" ? (
              <button type="button" className="btn btn-sm" onClick={() => emit(FRONTEND_EVENTS.cancelSongCapture)}>
                Cancel count-in
              </button>
            ) : (
              <>
                <button type="button" className="btn btn-sm song-capture-stop" onClick={() => emit(FRONTEND_EVENTS.stopSongCapture)}>
                  Stop and keep
                </button>
                <button type="button" className="btn btn-sm" onClick={() => emit(FRONTEND_EVENTS.cancelSongCapture)}>
                  Cancel
                </button>
              </>
            )}
            {captureSong && captureSection
                && (captureSong.id !== song.id || captureSection.id !== sectionId) ? (
              <button
                type="button"
                className="btn btn-sm"
                onClick={() => {
                  if (captureSong.id !== song.id) onActiveSongChange?.(captureSong.id);
                  setSelectedSectionId(captureSection.id);
                }}
              >
                Show section
              </button>
            ) : null}
          </div>
          {now && songCaptureHere ? <NowReadout now={now} /> : null}
        </div>
      ) : null}

      {songCapture?.active ? null : (
        <div className="song-transport" role="group" aria-label="Song transport">
          {transport.songPlaying || practiceRunning ? (
            <button type="button" className="btn song-transport-stop" onClick={stopEverything}>
              Stop
            </button>
          ) : (
            <>
              <button
                type="button"
                className="btn btn-sm"
                onClick={() => playFrom(0)}
                disabled={capturing || song.sections.length === 0}
                title="Play the song from the first section"
              >
                Play song
              </button>
              {selectedIndex > 0 ? (
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={() => playFrom(selectedIndex)}
                  disabled={capturing || song.sections.length === 0}
                  title={`Play the song from ${section?.name ?? "the selected section"}`}
                >
                  Play from {section?.name ?? "section"}
                </button>
              ) : null}
              <button
                type="button"
                className="btn btn-sm"
                onClick={() => startRehearsal(selectedIndex)}
                disabled={!canRehearse}
                title={barLength <= 0
                  ? "Waiting for the audio device"
                  : clickOn
                    ? `Count in and practice ${section?.name ?? "the selected section"} with the click`
                    : `Practice ${section?.name ?? "the selected section"} — the click is off, so it will be silent`}
              >
                Practice with click
              </button>
            </>
          )}

          {now ? <NowReadout now={now} /> : null}

          <span className="song-hint song-play-hint">
            {transport.songPlaying || practiceRunning
              ? practiceRunning && !clickOn
                ? "Click is off — practice is silent."
                : "Space stops. The arrangement marks the current section."
              : playHint}
          </span>
          <span className="song-hint song-shortcut-hint">
            Space: play or stop · R: record the selected section · Esc: stop or close a picker
          </span>
        </div>
      )}

      <div className="song-arrangement-wrap">
        <div className="song-arrangement" role="group" aria-label="Song arrangement">
          {song.sections.map((entry, index) => {
            const current = index === currentSectionIndex;
            const hasTake = entry.takes.length > 0;
            return (
              <button
                key={entry.id}
                type="button"
                className={`song-block song-tone-${sectionTone(entry.name)} ${entry.id === sectionId ? "is-selected" : ""} ${current ? "is-current" : ""}`}
                style={{ flexGrow: entry.bars }}
                onClick={() => setSelectedSectionId(entry.id)}
                aria-pressed={entry.id === sectionId}
                aria-label={`${entry.name}, ${entry.bars} bars, ${hasTake ? "has a take" : "no take"}`}
              >
                <span className="song-block-name">{entry.name}</span>
                <span className="song-block-foot">
                  <span className="song-block-bars">{entry.bars}</span>
                  {hasTake ? <span className="song-block-take" title="Has a take" aria-hidden="true" /> : null}
                </span>
              </button>
            );
          })}
          {song.sections.length === 0 ? (
            <span className="song-hint">No sections yet — add one below.</span>
          ) : null}
        </div>
        {playheadPercent !== null ? (
          <div
            className="song-arrangement-progress"
            role="progressbar"
            aria-label="Song position"
            aria-valuemin={0}
            aria-valuemax={100}
            aria-valuenow={playheadPercent}
          >
            <span style={{ width: `${playheadPercent}%` }} />
          </div>
        ) : null}
      </div>

      <div className="song-columns">
        <div className="song-sections" aria-label="Sections">
          {song.sections.map((entry, index) => {
            const summary = entry.chords.slice(0, 3).map((chord) => chord.symbol).join(" · ");
            const current = index === currentSectionIndex;
            const hasTake = entry.takes.length > 0;
            const legacySnippet = entry.snippetId > 0
              ? snippetMap.get(Number(entry.snippetId)) ?? null
              : null;
            return (
              <div
                key={entry.id}
                className={`song-row ${entry.id === sectionId ? "is-selected" : ""} ${current ? "is-current" : ""}`}
              >
                <button
                  type="button"
                  className="song-row-main"
                  onClick={() => setSelectedSectionId(entry.id)}
                  aria-pressed={entry.id === sectionId}
                >
                  <span className="song-row-index">{sectionStartBar(song, index) + 1}</span>
                  <span className={`song-row-take ${hasTake ? "has-take" : ""}`} aria-hidden="true" />
                  <span className="song-row-text">
                    <span className="song-row-name">{entry.name}</span>
                    <span className="song-row-meta">
                      {entry.bars} bars{summary ? ` · ${summary}` : ""}
                      {entry.lyrics ? " · lyrics" : ""}
                      {hasTake
                        ? ` · ${entry.takes.length} take${entry.takes.length === 1 ? "" : "s"}`
                        : " · no take"}
                      {entry.snippetId > 0
                        ? legacySnippet ? " · library link" : " · missing library link"
                        : ""}
                    </span>
                  </span>
                  {songCapture?.active && songCapture.songId === song.id && songCapture.sectionId === entry.id ? (
                    <span className="song-row-badge" aria-label="Recording this section">REC</span>
                  ) : null}
                </button>
              </div>
            );
          })}
          <div className="song-add">
            <button
              type="button"
              className="btn btn-sm song-add-section"
              onClick={() => setAddOpen((open) => !open)}
              aria-expanded={addOpen}
              aria-haspopup="true"
              title={sectionCapReached
                ? `The song already has ${SONG_LIMITS.maxSections} sections. Remove one before adding another.`
                : "Add a section after the selected one"}
            >
              Add section
            </button>
            {addOpen ? (
              <div className="song-add-menu" role="group" aria-label="Add a section">
                {SECTION_PRESET_OPTIONS.map((preset) => {
                  const allowed = canAddSongSection(song, preset.bars);
                  return (
                    <button
                      key={preset.id}
                      type="button"
                      className="song-add-option"
                      onClick={() => addSectionFromPreset(preset.id)}
                      disabled={!allowed}
                      title={allowed ? `Add a ${preset.bars}-bar ${preset.name} section` : addLimitReason(preset.bars)}
                    >
                      <span>{preset.name}</span>
                      <span className="song-add-bars">{preset.bars} bars</span>
                    </button>
                  );
                })}
              </div>
            ) : null}
          </div>
        </div>

        <div className="song-editor">
          {section ? (
            <>
              <div className="song-editor-head">
                <label className="song-field">
                  <span>Section</span>
                  <input
                    type="text"
                    value={sectionNameDraft}
                    maxLength={40}
                    onChange={(event) => setSectionNameDraft(event.target.value)}
                    onBlur={commitSectionName}
                    onKeyDown={(event) => { if (event.key === "Enter") commitSectionName(); }}
                    aria-label="Section name"
                  />
                </label>
                <label className="song-field">
                  <span>Bars</span>
                  <select
                    value={section.bars}
                    onChange={(event) => changeSectionBars(Number(event.target.value))}
                    aria-label="Section bars"
                    title={SECTION_BARS.some((bars) => !canSetSectionBars(song, section.id, bars))
                      ? `Bar counts past the ${SONG_LIMITS.maxTotalBars}-bar song limit are disabled.`
                      : undefined}
                  >
                    {SECTION_BARS.map((bars) => {
                      const allowed = canSetSectionBars(song, section.id, bars);
                      return (
                        <option key={bars} value={bars} disabled={!allowed} title={allowed ? undefined : barsLimitReason(bars)}>
                          {bars}
                        </option>
                      );
                    })}
                  </select>
                </label>
                <div className="song-editor-actions">
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={duplicateCurrentSection}
                    disabled={!canAddSongSection(song, section.bars)}
                    title={canAddSongSection(song, section.bars)
                      ? "Duplicate this section's plan (audio is not copied)"
                      : addLimitReason(section.bars)}
                  >
                    Duplicate
                  </button>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={() => moveCurrentSection(-1)}
                    disabled={selectedIndex === 0}
                  >
                    Move earlier
                  </button>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={() => moveCurrentSection(1)}
                    disabled={selectedIndex >= song.sections.length - 1}
                  >
                    Move later
                  </button>
                  <button
                    type="button"
                    className={`song-text-btn ${deleteSectionConfirm === section.id ? "is-danger" : ""}`}
                    onClick={removeCurrentSection}
                    onBlur={(event) => {
                      if (!event.currentTarget.contains(event.relatedTarget)
                          && deleteSectionConfirm === section.id) setDeleteSectionConfirm(null);
                    }}
                  >
                    {deleteSectionConfirm === section.id
                      ? `Confirm remove${takeCount > 0 ? ` (and ${takeCount} take${takeCount === 1 ? "" : "s"})` : ""}`
                      : "Remove section"}
                  </button>
                </div>
              </div>

              <div className="song-recording">
                <div className="song-recording-head">
                  <span className="song-subhead">Takes</span>
                  <span className="song-hint">
                    {takeCount > 0
                      ? `${takeCount} in this section`
                      : "No take yet"}
                  </span>
                </div>

                <div className="song-section-actions">
                  <button
                    type="button"
                    className="btn btn-sm song-section-record"
                    onClick={recordThisSection}
                    disabled={capturing || sectionTooLong}
                    title={sectionTooLong
                      ? "This section is longer than 2:00 at this tempo."
                      : clickOn
                        ? `Count in, then record ${section.bars} bars with the song tempo and click`
                        : `Record ${section.bars} bars immediately - the click is off, so there is no count-in`}
                  >
                    Record
                  </button>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={playSelectedSection}
                    disabled={capturing || (!loopingThisSection && section.takes.length === 0)}
                    title={loopingThisSection
                      ? "Stop the section loop"
                      : section.takes.length === 0
                        ? "This section has no take yet — record or import one to loop it."
                        : "Play the selected section with the click, on a loop"}
                  >
                    {loopingThisSection ? "Stop loop" : "Loop section"}
                  </button>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={() => setLinkOpen((open) => !open)}
                    aria-expanded={linkOpen}
                  >
                    Import
                  </button>
                </div>

                {sectionTooLong ? (
                  <p className="song-hint song-tempo-warn">
                    This section is longer than 2:00 at this tempo. Shorten it or raise the tempo.
                  </p>
                ) : null}

                {!clickOn ? (
                  <p className="song-hint song-tempo-warn">
                    Click is off — recording starts immediately without a count-in, and practice is silent.
                  </p>
                ) : countInBeats === 0 ? (
                  <p className="song-hint song-tempo-warn">
                    Count-in is off — recording starts immediately.
                  </p>
                ) : null}

                {takeCount >= MAX_TAKES ? (
                  <p className="song-hint song-tempo-warn">
                    This section holds {MAX_TAKES} takes. The next recording replaces the oldest.
                  </p>
                ) : null}

                {takeCount === 0 ? (
                  <p className="song-hint">
                    Record this section, or import a library recording. Takes stay in the song,
                    not in the library.
                  </p>
                ) : (
                  <div className="song-take-list" role="group" aria-label="Section takes">
                    {sortedTakes.map((take) => {
                      const active = take.id === section.activeTakeId;
                      const bpmMismatch = take.recordedBpm > 0
                        && Math.abs(take.recordedBpm - song.bpm) > 0.5;
                      const date = takeDateLabel(take);
                      return (
                        <div key={take.id} className={`song-take ${active ? "is-active" : ""}`}>
                          <button
                            type="button"
                            className="song-take-select"
                            aria-pressed={active}
                            onClick={() => selectTake(take)}
                          >
                            <span className="song-take-dot" aria-hidden="true">{active ? "●" : "○"}</span>
                            <span className="song-take-title">
                              <span className="song-take-name">
                                {takeLabel(take)}
                                {active ? <span className="song-take-active">In song</span> : null}
                                {take.dryFile ? <span className="chip chip-di" title="Clean 24-bit dry (DI) companion saved">DI</span> : null}
                              </span>
                              <span className="song-link-meta">
                                {takeDurationSeconds(take).toFixed(1)} s
                                {take.recordedBpm > 0 ? ` · ${Math.round(take.recordedBpm)} BPM` : ""}
                                {` · ${take.bars} bars`}
                                {date ? ` · ${date}` : ""}
                              </span>
                            </span>
                          </button>
                          {take.dryFile ? (
                            <button
                              type="button"
                              className="song-text-btn"
                              onClick={() => emit(FRONTEND_EVENTS.exportSongTakeDry, {
                                songId: song.id,
                                sectionId: section.id,
                                takeId: take.id,
                              })}
                              title="Export the clean 24-bit dry (DI) file for this take"
                            >
                              Export DI
                            </button>
                          ) : null}
                          <button
                            type="button"
                            className={`song-text-btn song-take-delete ${deleteTakeConfirm === take.id ? "is-danger" : ""}`}
                            onClick={() => deleteTake(take)}
                            onBlur={(event) => {
                              if (!event.currentTarget.contains(event.relatedTarget)
                                  && deleteTakeConfirm === take.id) setDeleteTakeConfirm(null);
                            }}
                            aria-label={deleteTakeConfirm === take.id
                              ? `Confirm delete ${takeLabel(take)}`
                              : `Delete ${takeLabel(take)}`}
                          >
                            {deleteTakeConfirm === take.id ? "Confirm delete" : "Delete"}
                          </button>
                          {bpmMismatch ? (
                            <p className="song-hint song-tempo-warn song-take-warn">
                              Recorded at {Math.round(take.recordedBpm)} BPM — it won't follow the song tempo.
                            </p>
                          ) : null}
                        </div>
                      );
                    })}
                  </div>
                )}

                {takeCount > 0 ? (
                  <p className="song-hint">The take marked “In song” plays in the song.</p>
                ) : null}

                {section.snippetId > 0 ? (
                  <div className="song-recording-card">
                    <span className="song-hint">
                      Old library link: {snippetMap.get(Number(section.snippetId))?.name ?? "missing"}.
                      Copying the audio into the song leaves the library original in place.
                    </span>
                    <button
                      type="button"
                      className="btn btn-sm"
                      onClick={() => emit(FRONTEND_EVENTS.importSongTake, {
                        songId: song.id,
                        sectionId: section.id,
                        snippetId: Number(section.snippetId),
                      })}
                    >
                      Copy into song
                    </button>
                  </div>
                ) : null}

                {linkOpen ? (
                  <div className="song-link-picker" role="dialog" aria-label="Import a library recording">
                    <div className="song-picker-head">
                      <span>Import a recording ({linkOptions.length})</span>
                      <button type="button" className="song-icon-btn" onClick={() => setLinkOpen(false)} aria-label="Close import picker">×</button>
                    </div>
                    <p className="song-hint">Newest first - copies it into this song.</p>
                    <input
                      type="search"
                      value={linkQuery}
                      onChange={(event) => setLinkQuery(event.target.value)}
                      placeholder="Search name, key or notes"
                      aria-label="Search recordings"
                      autoFocus
                    />
                    <div className="song-link-list">
                      {linkOptions.length === 0 ? (
                        <p className="song-hint">No matching recordings.</p>
                      ) : linkOptions.map((snippet) => (
                        <button
                          key={snippet.id}
                          type="button"
                          className="song-link-option"
                          onClick={() => importSnippet(snippet)}
                        >
                          <span>{snippet.name}</span>
                          <span className="song-link-meta">
                            {snippetDateLabel(snippet) ? `${snippetDateLabel(snippet)} · ` : ""}
                            {snippet.key ? `${snippet.key} · ` : ""}
                            {Number(snippet.durationSeconds ?? 0).toFixed(1)} s
                          </span>
                        </button>
                      ))}
                    </div>
                  </div>
                ) : null}
              </div>

              <div className="song-chord-head">
                <span className="song-subhead">Chords</span>
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={() => setFillOpen((open) => !open)}
                  aria-expanded={fillOpen}
                >
                  Fill progression
                </button>
                {fillOpen ? (
                  <div className="song-fill" role="group" aria-label="Fill this section's chords">
                    <span className="song-hint">Replaces this section's chords.</span>
                    {templates.map((template) => (
                      <button
                        key={template.id}
                        type="button"
                        className="song-chip"
                        onClick={() => {
                          emitSave(suggestChords(workingSong(), section.id, template.id));
                          setFillOpen(false);
                        }}
                      >
                        {template.name}
                      </button>
                    ))}
                  </div>
                ) : null}
              </div>

              <div
                className="song-chord-grid"
                role="group"
                aria-label={`Chords, one cell per bar (${section.bars} bars)`}
                style={{ gridTemplateColumns: `repeat(${Math.min(CHORD_ROWS, section.bars)}, minmax(0, 1fr))` }}
              >
                {Array.from({ length: section.bars }, (_, bar) => {
                  const event = section.chords.find((chord) => chord.bar === bar);
                  const held = event ? null : chordAtBar(section, bar);
                  const current = selectedIndex === currentSectionIndex && currentChordBar === bar;
                  const pickerBar = chordPicker
                    && chordPicker.sectionId === section.id
                    && chordPicker.bar === bar;
                  return (
                    <button
                      key={bar}
                      type="button"
                      className={`song-chord-cell ${event ? "has-chord" : held ? "is-held" : ""} ${current ? "is-current" : ""} ${pickerBar ? "is-picker" : ""}`}
                      onClick={() => setChordPicker({ sectionId: section.id, bar })}
                      aria-label={`Bar ${bar + 1}${event ? `: ${event.symbol}` : held ? `, ${held.symbol} held` : ", no chord"}`}
                      aria-haspopup="true"
                    >
                      {event ? event.symbol : held ? held.symbol : "+"}
                    </button>
                  );
                })}
              </div>

              {chordPicker && chordPicker.sectionId === section.id ? (
                <div className="song-chord-picker" role="dialog" aria-label={`Chord for bar ${chordPicker.bar + 1}`}>
                  <div className="song-picker-head">
                    <span>Bar {chordPicker.bar + 1} of {section.bars}</span>
                    <button type="button" className="song-icon-btn" onClick={() => setChordPicker(null)} aria-label="Close chord picker">×</button>
                  </div>
                  <p className="song-hint">Choosing a chord moves the picker to the next bar. Escape closes it.</p>
                  <div className="song-chord-group">
                    <span className="song-subhead">Diatonic</span>
                    <div className="song-chord-options">
                      {diatonicChords.map((chord) => (
                        <button
                          key={`d-${chord.id}`}
                          type="button"
                          className={`song-chord-option ${pickerChord?.symbol === chord.symbol && pickerChord?.name === chord.name ? "is-assigned" : ""}`}
                          onClick={() => chooseChord(chord)}
                        >
                          <span className="song-chord-roman">{chord.roman}</span>
                          <span>{chord.symbol}</span>
                        </button>
                      ))}
                    </div>
                  </div>
                  <div className="song-chord-group">
                    <span className="song-subhead">Borrowed</span>
                    <div className="song-chord-options">
                      {borrowedChords.map((chord) => (
                        <button
                          key={`b-${chord.id}`}
                          type="button"
                          className={`song-chord-option ${pickerChord?.symbol === chord.symbol && pickerChord?.name === chord.name ? "is-assigned" : ""}`}
                          title={chord.label}
                          onClick={() => chooseChord(chord)}
                        >
                          <span className="song-chord-roman">{chord.roman}</span>
                          <span>{chord.symbol}</span>
                        </button>
                      ))}
                    </div>
                  </div>
                  <button type="button" className="btn btn-sm" onClick={clearChord}>
                    Clear bar
                  </button>
                </div>
              ) : null}

              <label className="song-field song-idea">
                <span>Melody / idea</span>
                <input
                  type="text"
                  value={ideaDraft}
                  maxLength={200}
                  onChange={(event) => setIdeaDraft(event.target.value)}
                  onBlur={commitIdea}
                  onKeyDown={(event) => { if (event.key === "Enter") commitIdea(); }}
                  aria-label="Section melody or idea"
                />
              </label>

              <label className="song-field song-lyrics">
                <span>Lyrics</span>
                <textarea
                  rows={4}
                  value={lyricsDraft}
                  maxLength={2000}
                  placeholder="One line per lyric line"
                  onChange={(event) => setLyricsDraft(event.target.value)}
                  onBlur={commitLyrics}
                  onKeyDown={(event) => {
                    if (event.key === "Enter" && (event.ctrlKey || event.metaKey)) {
                      event.preventDefault();
                      commitLyrics();
                    }
                  }}
                  aria-label="Section lyrics"
                />
              </label>
            </>
          ) : (
            <p className="song-hint">Add a section to start planning.</p>
          )}
        </div>
      </div>

      <div className="song-footer">
        <div className="song-footer-actions">
          <button type="button" className="btn btn-sm" onClick={() => emit(FRONTEND_EVENTS.exportSong, { songId: song.id })}>Export mix</button>
          <button type="button" className="btn btn-sm" onClick={() => emit(FRONTEND_EVENTS.openSongFolder, { songId: song.id })}>Open song folder</button>
          <button type="button" className="btn btn-sm" onClick={copyChart}>{copied ? "Copied" : "Copy chart"}</button>
        </div>
        <button
          type="button"
          className={`btn btn-sm song-delete ${deleteConfirm ? "is-confirming" : ""}`}
          onClick={deleteSong}
          onBlur={(event) => {
            if (!event.currentTarget.contains(event.relatedTarget) && deleteConfirm)
              setDeleteConfirm(false);
          }}
        >
          {deleteConfirm ? "Confirm delete" : "Delete song"}
        </button>
      </div>
    </div>
  );
}
