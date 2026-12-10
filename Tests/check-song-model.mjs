#!/usr/bin/env node
// Regression check for the pure song-builder model (ticket 0065).
//
// The helpers live in WebUI/src/songModel.js (plain ESM, no DOM), so this
// script imports them directly and asserts templates, bar/duration math,
// editing helpers, chord suggestions, the chart text and normaliseSong.
// Run directly (`node Tests/check-song-model.mjs`) or via CTest
// (`SongModel`).

import {
  SECTION_BARS,
  SECTION_PRESETS,
  SONG_TEMPLATES,
  activeTake,
  addSection,
  barSamples,
  canAddSongSection,
  canSetSectionBars,
  chartText,
  chordAtBar,
  chordTemplates,
  createSong,
  duplicateSection,
  formatSongDuration,
  insertSectionFromPreset,
  moveSection,
  newSongId,
  nextChordAfter,
  normaliseChords,
  normaliseSong,
  rehearsalAt,
  rehearsalStartSample,
  removeSection,
  sectionChordLine,
  sectionStartBar,
  sectionTone,
  setChordAtBar,
  setSectionBars,
  snippetBarsAtSongTempo,
  snippetIdsInOrder,
  SONG_LIMITS,
  songLinkOptions,
  songDurationSeconds,
  songPlaybackAt,
  songTakeCoverage,
  suggestChords,
  takeDurationSeconds,
  takeLabel,
  totalBars,
  updateSection,
} from "../WebUI/src/songModel.js";

let failures = 0;

function check(cond, message) {
  if (!cond) {
    failures += 1;
    console.error(`FAIL ${message}`);
  }
}

function eq(actual, expected, message) {
  const ok = JSON.stringify(actual) === JSON.stringify(expected);
  check(ok, `${message} (got ${JSON.stringify(actual)}, expected ${JSON.stringify(expected)})`);
}

const symbolsOf = (section) => section.chords.map((chord) => `${chord.bar}:${chord.symbol}`).join(" ");

// --- Constants ------------------------------------------------------------

eq(SECTION_BARS, [1, 2, 4, 8, 12, 16], "section bar values");
check(SECTION_PRESETS.length >= 4, "section presets exist");
eq(SECTION_PRESETS.map((preset) => `${preset.name}:${preset.bars}`),
  ["Intro:4", "Verse:8", "Pre-Chorus:4", "Chorus:8", "Bridge:8", "Solo:8", "Outro:4"],
  "section preset list");
eq(SONG_TEMPLATES.map((template) => template.id), ["pop", "blues", "blank"], "template ids");

// --- Templates ------------------------------------------------------------

const pop = createSong({ name: "Pop", keyRoot: 0, keyScale: "major", bpm: 120, template: "pop" });
eq(pop.sections.map((section) => `${section.name}:${section.bars}`),
  ["Intro:4", "Verse:8", "Chorus:8", "Verse:8", "Chorus:8", "Outro:4"], "pop sections");
eq(totalBars(pop), 40, "pop total bars");
eq(pop.sections[1].chords.map((chord) => chord.symbol), ["C", "G", "Am", "F"], "pop verse chords");
eq(pop.sections[1].chords.map((chord) => chord.bar), [0, 2, 4, 6], "pop verse chord bars");
check(pop.sections.every((section) => section.chords.length > 0), "pop every section has chords");
check(pop.sections.every((section) => section.lyrics === ""), "template sections start without lyrics");
check(pop.sections.every((section) => section.id.startsWith("s")), "pop section ids");

const popMinor = createSong({ name: "Pop minor", keyRoot: 9, keyScale: "minor", bpm: 100, template: "pop" });
eq(popMinor.sections[1].chords.map((chord) => chord.symbol), ["Am", "F", "C", "G"], "pop minor verse chords");

const blues = createSong({ name: "Blues", keyRoot: 0, keyScale: "major", bpm: 90, template: "blues" });
eq(blues.sections.map((section) => `${section.name}:${section.bars}`),
  ["Intro:4", "12-bar 1:12", "12-bar 2:12", "Outro:4"], "blues sections");
eq(totalBars(blues), 32, "blues total bars");
eq(blues.sections[1].chords.length, 12, "blues 12 chord events");
eq(blues.sections[1].chords.map((chord) => chord.symbol),
  ["C", "C", "C", "C", "F", "F", "C", "C", "G", "F", "C", "G"], "blues 12-bar pattern");
eq(blues.sections[1].chords.map((chord) => chord.bar), [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11],
  "blues fixed bar positions");

const blank = createSong({ name: "Blank", template: "blank" });
eq(blank.sections.length, 1, "blank one section");
eq(blank.sections[0].bars, 8, "blank section bars");
eq(blank.sections[0].chords.length, 0, "blank no chords");

// --- Bar and duration math ------------------------------------------------

check(Math.abs(barSamples(120, { numerator: 4, denominator: 4 }, 48000) - 96000) < 1e-6,
  "4/4 bar samples at 120 BPM");
check(Math.abs(barSamples(120, { numerator: 6, denominator: 8 }, 48000) - 72000) < 1e-6,
  "6/8 bar samples at 120 BPM");
check(Math.abs(barSamples(60, { numerator: 4, denominator: 4 }, 44100) - 176400) < 1e-6,
  "4/4 bar samples at 60 BPM");
check(Math.abs(songDurationSeconds(pop) - 80) < 1e-6, "pop duration at 120 BPM");
eq(formatSongDuration(80), "1:20", "duration formatting");
eq(formatSongDuration(0), "0:00", "zero duration formatting");
eq(sectionStartBar(pop, 0), 0, "first section starts at 0");
eq(sectionStartBar(pop, 2), 12, "chorus starts after intro + verse");

eq(snippetBarsAtSongTempo({ durationSeconds: 8 }, pop), 4, "snippet bars at song tempo");
eq(snippetBarsAtSongTempo({ durationSeconds: 0 }, pop), 0, "unknown snippet length");
eq(snippetBarsAtSongTempo({ durationSeconds: 999 }, pop), 16, "snippet bars clamp");

// --- Editing helpers ------------------------------------------------------

let edited = addSection(pop);
eq(edited.sections.length, 7, "add section");
eq(edited.sections[6].name, "Section 7", "added section name");
check(!pop.sections.some((section) => section.name === "Section 7"), "addSection is immutable");

edited = addSection(pop, { name: "Bridge", bars: 4 });
eq(edited.sections[6].bars, 4, "added section bars");
eq(edited.sections[6].id.length > 0, true, "added section id");

eq(removeSection(pop, "s2").sections.map((section) => section.name),
  ["Intro", "Chorus", "Verse", "Chorus", "Outro"], "remove section");
eq(removeSection(pop, "missing"), pop, "remove unknown section is a no-op");

eq(moveSection(pop, "s2", -1).sections.map((section) => section.name),
  ["Verse", "Intro", "Chorus", "Verse", "Chorus", "Outro"], "move section up");
eq(moveSection(pop, "s2", 1).sections.map((section) => section.name),
  ["Intro", "Chorus", "Verse", "Verse", "Chorus", "Outro"], "move section down");
eq(moveSection(pop, "s1", -1), pop, "move out of range is a no-op");

const updated = updateSection(pop, "s1", { idea: "quiet", snippetId: 12 });
eq(updated.sections[0].idea, "quiet", "update section idea");
eq(updated.sections[0].snippetId, 12, "update section link");

eq(addSection(pop).sections[6].lyrics, "", "added section has empty lyrics");
const lyricalSection = updateSection(pop, "s1", { lyrics: "hold the line\nuntil the chorus" });
eq(lyricalSection.sections[0].lyrics, "hold the line\nuntil the chorus", "update section lyrics");
eq(updateSection(lyricalSection, "s1", { name: "Intro 2" }).sections[0].lyrics,
  "hold the line\nuntil the chorus", "an unrelated patch keeps the lyrics");

// setSectionBars drops chord events past the new end.
const shortened = setSectionBars(pop, "s2", 2);
eq(shortened.sections[1].bars, 2, "section bars shortened");
eq(shortened.sections[1].chords.map((chord) => chord.bar), [0], "chords past the new end dropped");

// --- Chord normalisation --------------------------------------------------

eq(normaliseChords([
  { bar: 3, symbol: "G", name: "G major" },
  { bar: 0, symbol: "C", name: "C major" },
  { bar: 0, symbol: "D", name: "duplicate bar" },
  { bar: 9, symbol: "X", name: "out of range" },
  { bar: 1, symbol: "   ", name: "blank" },
], 4).map((chord) => `${chord.bar}:${chord.symbol}`), ["0:C", "3:G"], "normalise chords");

const chorded = setChordAtBar(blank, "s1", 2, { symbol: "Am", name: "A minor" });
eq(chorded.sections[0].chords[0].bar, 2, "set chord bar");
eq(chorded.sections[0].chords[0].symbol, "Am", "set chord symbol");
eq(setChordAtBar(chorded, "s1", 2, { symbol: "C" }).sections[0].chords.map((chord) => chord.symbol),
  ["C"], "replace chord at a bar");
eq(setChordAtBar(chorded, "s1", 99, { symbol: "C" }), chorded, "out-of-range chord is a no-op");
eq(setChordAtBar(chorded, "s1", 2, { symbol: "" }).sections[0].chords.length, 0,
  "blank chord clears the bar");
eq(sectionChordLine({ bars: 4, chords: [{ bar: 1, symbol: "Am" }] }), "- | Am | Am | Am",
  "held chord line");

// --- Suggestions ----------------------------------------------------------

const suggestSong = createSong({ name: "Suggest", keyRoot: 0, keyScale: "major", template: "blank" });
const majorSuggested = suggestChords(suggestSong, "s1", "I-V-vi-IV");
eq(majorSuggested.sections[0].chords.map((chord) => chord.symbol), ["C", "G", "Am", "F"],
  "major I-V-vi-IV suggestions");
eq(majorSuggested.sections[0].chords.map((chord) => chord.bar), [0, 2, 4, 6],
  "major suggestions placed evenly");

const minorSuggestSong = createSong({ name: "Minor", keyRoot: 9, keyScale: "minor", template: "blank" });
eq(suggestChords(minorSuggestSong, "s1", "i-VI-III-VII").sections[0].chords.map((chord) => chord.symbol),
  ["Am", "F", "C", "G"], "minor i-VI-III-VII suggestions");

// The minor 12-bar uses the borrowed harmonic-minor V, so a 12-bar section
// covers the whole turnaround (the 8-bar blank clips it before the V).
const minorTwelveSong = setSectionBars(minorSuggestSong, "s1", 12);
const minorTwelve = suggestChords(minorTwelveSong, "s1", "12-bar");
eq(minorTwelve.sections[0].chords.map((chord) => chord.symbol),
  ["Am", "Am", "Am", "Am", "Dm", "Dm", "Am", "Am", "E", "Dm", "Am", "E"],
  "minor 12-bar uses the borrowed harmonic-minor V");
eq(minorTwelve.sections[0].chords.map((chord) => chord.bar),
  [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11], "minor 12-bar fixed positions");

const twelve = suggestChords(suggestSong, "s1", "12-bar");
eq(twelve.sections[0].chords.length, 8, "12-bar clipped to an 8-bar section");
eq(twelve.sections[0].chords.map((chord) => chord.symbol),
  ["C", "C", "C", "C", "F", "F", "C", "C"], "12-bar first eight bars");

const wideTwelve = suggestChords(createSong({ name: "12", template: "blank", keyRoot: 0 }), "s1", "12-bar");
eq(wideTwelve.sections[0].chords.length, 8, "blank section is 8 bars");

eq(chordTemplates("major").map((template) => template.id),
  ["I-V-vi-IV", "I-IV-V", "vi-IV-I-V", "12-bar"], "major suggestion templates");
eq(chordTemplates("minor").map((template) => template.id),
  ["i-VI-III-VII", "i-iv-v", "12-bar"], "minor suggestion templates");
eq(suggestChords(suggestSong, "s1", "nope"), suggestSong, "unknown suggestion template");

// --- Chart text -----------------------------------------------------------

const chartSong = updateSection(
  updateSection(chorded, "s1", { name: "Verse", idea: "soft pick", snippetId: 4, recordedBars: 4 }),
  "s1",
  {},
);
const chart = chartText(chartSong, { 4: { id: 4, name: "Verse take" } });
check(chart.startsWith("# Blank"), "chart title");
check(chart.includes("C major"), "chart key");
check(chart.includes("8 bars"), "chart bar count");
check(chart.includes("## Verse (8 bars)"), "chart section heading");
check(chart.includes("- | - | Am | Am | Am | Am | Am | Am"), "chart chord line");
check(chart.includes("Idea: soft pick"), "chart idea");
check(chart.includes("Recording: Verse take"), "chart recording");
check(!chart.includes("Lyrics:"), "chart omits empty lyrics");
const lyricChart = chartText(
  updateSection(chartSong, "s1", { lyrics: "hold the line\nuntil the chorus" }),
  { 4: { id: 4, name: "Verse take" } },
);
check(lyricChart.includes("Lyrics:"), "chart lyrics heading");
check(lyricChart.includes("hold the line\nuntil the chorus"), "chart lyric lines verbatim");
check(lyricChart.indexOf("Idea: soft pick") < lyricChart.indexOf("Lyrics:"),
  "chart lyrics come after the idea");
check(lyricChart.indexOf("Lyrics:") < lyricChart.indexOf("Recording: Verse take"),
  "chart lyrics come before the recording");
check(chartText(chartSong, {}).includes("Recording: (missing)"), "chart missing recording");
eq(chartText(null, {}), "", "chart of no song");

// --- Snippet order and tones ---------------------------------------------

const orderSong = updateSection(
  updateSection(updateSection(blank, "s1", { snippetId: 5 }), "s1", {}),
  "s1",
  {},
);
eq(snippetIdsInOrder(orderSong), [5], "snippet order single");
const multi = normaliseSong({
  name: "Order",
  sections: [
    { id: "a", name: "A", bars: 1, snippetId: 5 },
    { id: "b", name: "B", bars: 1, snippetId: 0 },
    { id: "c", name: "C", bars: 1, snippetId: 7 },
    { id: "d", name: "D", bars: 1, snippetId: 5 },
  ],
});
eq(snippetIdsInOrder(multi), [5, 7], "snippet order de-duplicated");

eq(sectionTone("Intro"), "intro", "tone intro");
eq(sectionTone("Chorus 2"), "chorus", "tone chorus");
eq(sectionTone("Pre-Chorus"), "other", "tone unknown");
eq(sectionTone(""), "other", "tone empty");

// --- Rehearsal (0066) -----------------------------------------------------

// 2 + 4 bars at a round 1000 samples per bar, 4/4.
const rehearsalSong = normaliseSong({
  name: "Rehearsal",
  bpm: 120,
  numerator: 4,
  denominator: 4,
  sections: [
    { id: "a", name: "Intro", bars: 2, chords: [{ bar: 0, symbol: "C", name: "C major" }] },
    { id: "b", name: "Verse", bars: 4,
      chords: [{ bar: 0, symbol: "Am", name: "A minor" }, { bar: 2, symbol: "F", name: "F major" }] },
  ],
});
const BAR = 1000;
const LEAD = 1000;
const at = (position, options = {}) => rehearsalAt(rehearsalSong, position, {
  startSample: 0,
  leadInSamples: LEAD,
  barSamples: BAR,
  ...options,
});
const atFrom = (position, startSample) => rehearsalAt(rehearsalSong, position, {
  startSample,
  leadInSamples: LEAD,
  barSamples: BAR,
});

// Count-in: one full bar of lead-in, beat 1..4 of the meter.
eq(at(0).phase, "countin", "count-in starts at beat 1");
eq(at(0).countInBeat, 1, "count-in first beat");
eq(at(249).countInBeat, 1, "count-in still beat 1");
eq(at(250).countInBeat, 2, "count-in beat 2");
eq(at(999).countInBeat, 4, "count-in last beat");
eq(at(0).sectionIndex, 0, "count-in names the first section");
eq(at(0).chord, null, "count-in has no chord");
eq(at(1000).phase, "playing", "the song starts after the lead-in");
eq(rehearsalAt(rehearsalSong, 0, { startSample: 0, leadInSamples: 0, barSamples: BAR }).phase,
  "playing", "no count-in starts playing immediately");

// First bar and the held chord.
eq(at(1000).barInSong, 0, "first bar of the song");
eq(at(1000).sectionIndex, 0, "first bar is in the first section");
eq(at(1000).barInSection, 0, "first bar in section");
eq(at(1000).chord?.symbol, "C", "first bar chord");
eq(at(2000).chord?.symbol, "C", "chord held across bars");

// Section boundary: bar 2 is the Verse.
eq(at(2000).barInSong, 1, "bar 2 stays in the Intro");
eq(at(2000).sectionIndex, 0, "bar 2 section");
eq(at(3000).barInSong, 2, "bar 3 is the first Verse bar");
eq(at(3000).sectionIndex, 1, "bar 3 section");
eq(at(3000).barInSection, 0, "bar 3 is Verse bar 1");
eq(at(3000).chord?.symbol, "Am", "Verse first chord");
eq(at(4000).chord?.symbol, "Am", "Verse chord held");
eq(at(5000).chord?.symbol, "F", "Verse chord change at bar 3");
eq(at(6000).chord?.symbol, "F", "last Verse bar holds F");

// End: past the last bar is done, naming the last position.
eq(at(7000).phase, "done", "past the last bar is done");
eq(at(7000).sectionIndex, 1, "done keeps the last section");
eq(at(7000).barInSection, 3, "done keeps the last bar in section");
eq(at(7000).barInSong, 5, "done keeps the last song bar");
eq(at(7000).chord?.symbol, "F", "done keeps the last chord");
eq(at(999999).phase, "done", "far past the end is done");

// A later-section run: the lead-in plays on that section's first bar and the
// position is mapped relative to the run start, never from bar 0.
eq(atFrom(2000, 2000).phase, "countin", "later-section run counts in at its first bar");
eq(atFrom(2000, 2000).sectionIndex, 1, "count-in highlights the started section");
eq(atFrom(2000, 2000).barInSong, 2, "count-in names the section's first bar");
eq(atFrom(2999, 2000).phase, "countin", "the lead-in runs a full bar");
eq(atFrom(2999, 2000).countInBeat, 4, "last count-in beat of the lead-in");
eq(atFrom(3000, 2000).phase, "playing", "the song starts on the next downbeat");
eq(atFrom(3000, 2000).sectionIndex, 1, "later-section start maps to that section");
eq(atFrom(3000, 2000).barInSection, 0, "later-section start is its first bar");
eq(atFrom(3000, 2000).barInSong, 2, "later-section start is that song bar");
eq(atFrom(3000, 2000).chord?.symbol, "Am", "later-section first chord");
eq(atFrom(6999, 2000).barInSong, 5, "last bar before the absolute end");
eq(atFrom(7000, 2000).phase, "done", "later-section run ends at the absolute end");
eq(atFrom(7000, 2000).sectionIndex, 1, "later-section done keeps the last section");

// Invalid math is idle.
eq(rehearsalAt(null, 1000, { barSamples: BAR }).phase, "idle", "no song is idle");
eq(rehearsalAt(normaliseSong({ name: "Empty", sections: [] }), 0,
  { barSamples: BAR }).phase, "idle", "empty song is idle");
eq(rehearsalAt(rehearsalSong, 0, { barSamples: 0 }).phase, "idle", "zero bar length is idle");

// Start samples: the section's first bar (the lead-in bar), never + lead-in.
eq(rehearsalStartSample(rehearsalSong, 0, BAR), 0, "rehearse song starts at bar 0");
eq(rehearsalStartSample(rehearsalSong, 1, BAR), 2000, "rehearse from the Verse starts at its first bar");
eq(rehearsalStartSample(rehearsalSong, -3, BAR), 0, "negative section index clamps to the top");
eq(rehearsalStartSample(rehearsalSong, 1, 0), 0, "no bar length yields 0");
eq(rehearsalStartSample(null, 0, BAR), 0, "no song yields 0");

// --- Playback position + next chord (0068 pass) ---------------------------

// The playback helper has no lead-in: bar 0 at position 0.
eq(songPlaybackAt(rehearsalSong, 0, { barSamples: BAR }).phase, "playing",
  "playback has no count-in");
eq(songPlaybackAt(rehearsalSong, 0, { barSamples: BAR }).barInSong, 0,
  "playback starts at the first bar");
eq(songPlaybackAt(rehearsalSong, 0, { barSamples: BAR }).chord?.symbol, "C",
  "playback first chord");
eq(songPlaybackAt(rehearsalSong, 2500, { barSamples: BAR }).sectionIndex, 1,
  "playback crosses into the Verse");
eq(songPlaybackAt(rehearsalSong, 2500, { barSamples: BAR }).barInSection, 0,
  "playback maps the bar inside the Verse");
eq(songPlaybackAt(rehearsalSong, 2500, { barSamples: BAR }).barFraction, 0.5,
  "playback reports the bar fraction");
check(songPlaybackAt(rehearsalSong, 3000, { barSamples: BAR }).progress > 0.49,
  "playback progress advances");
eq(songPlaybackAt(rehearsalSong, 7000, { barSamples: BAR }).phase, "done",
  "playback reports done past the last bar");
eq(songPlaybackAt(null, 0, { barSamples: BAR }).phase, "idle",
  "playback of no song is idle");
eq(songPlaybackAt(rehearsalSong, 0, { barSamples: 0 }).phase, "idle",
  "playback with no bar length is idle");

// Next chord looks past the current section and skips empty ones.
eq(nextChordAfter(rehearsalSong, 0, 0)?.symbol, "Am",
  "next chord crosses into the following section");
eq(nextChordAfter(rehearsalSong, 0, 0)?.sectionIndex, 1,
  "next chord names its section");
eq(nextChordAfter(rehearsalSong, 1, 1)?.symbol, "F", "next chord inside the section");
eq(nextChordAfter(rehearsalSong, 1, 3), null, "no next chord at the end");
const gapSong = normaliseSong({ name: "Gap", sections: [
  { id: "a", name: "A", bars: 2, chords: [{ bar: 0, symbol: "C" }] },
  { id: "b", name: "B", bars: 2 },
  { id: "c", name: "C", bars: 2, chords: [{ bar: 1, symbol: "G" }] },
] });
eq(nextChordAfter(gapSong, 0, 0)?.symbol, "G", "next chord skips a section without chords");
eq(nextChordAfter(gapSong, 0, 0)?.barInSection, 1, "next chord keeps its bar");
eq(nextChordAfter(gapSong, 2, 1), null, "next chord at the absolute end");

// The section loop wraps the position inside the looped section.
const looped = songPlaybackAt(rehearsalSong, 6500, { barSamples: BAR, loopSection: true });
eq(looped.phase, "playing", "looped playback stays playing");
eq(looped.sectionIndex, 1, "looped playback stays in the section");
eq(looped.barInSection, 0, "looped playback wraps to the section start");
eq(looped.barInSong, 2, "looped playback keeps the absolute bar");

// Held chords are reported, and a bar without a chord has none.
eq(chordAtBar(rehearsalSong.sections[1], 1)?.symbol, "Am", "held chord");
eq(chordAtBar(rehearsalSong.sections[1], 3)?.symbol, "F", "last held chord");
eq(chordAtBar(rehearsalSong.sections[0], 1)?.symbol, "C", "held chord to the section end");

// Take labels come from the tN id.
eq(takeLabel({ id: "t1" }), "Take 1", "take label from t1");
eq(takeLabel({ id: "t12" }), "Take 12", "take label from t12");
eq(takeLabel({ id: "legacy" }), "Take legacy", "take label falls back to the id");
eq(takeLabel(null), "Take", "take label without a take");

// Add-section presets insert after the anchor and never touch the anchor.
const insertedPreset = insertSectionFromPreset(pop, "chorus", "s2");
eq(insertedPreset.sections.length, 7, "preset adds one section");
eq(insertedPreset.sections.map((section) => section.name),
  ["Intro", "Verse", "Chorus", "Chorus", "Verse", "Chorus", "Outro"],
  "preset is inserted after the selected section");
eq(insertedPreset.sections[2].bars, 8, "preset bars");
eq(insertedPreset.sections[1].chords.length, 4, "inserting a preset leaves the anchor chords");
const blankInsert = insertSectionFromPreset(pop, "blank", "s1");
eq(blankInsert.sections[1].name, "Section 7", "blank preset default name");
eq(blankInsert.sections[1].bars, 8, "blank preset bars");
eq(insertSectionFromPreset(pop, "intro", null).sections[6].name, "Intro",
  "a preset without an anchor appends");
eq(insertSectionFromPreset(null, "intro", "s1"), null, "no song is a no-op");

// --- Song limits: refuse instead of truncating the tail (0068 pass) -------

eq(SONG_LIMITS, { maxSections: 64, maxTotalBars: 512 }, "song limits");

// 64 one-bar sections: the section cap, not the bar cap.
const sectionCap = normaliseSong({
  name: "Section cap",
  sections: Array.from({ length: 64 }, (_, index) => ({
    id: `c${index}`, name: `S${index}`, bars: 1,
  })),
});
eq(sectionCap.sections.length, 64, "section cap fixture");
check(!canAddSongSection(sectionCap, 1), "section cap predicate refuses");
check(addSection(sectionCap, { name: "Extra", bars: 1 }) === sectionCap,
  "addSection at the section cap is a no-op");
check(duplicateSection(sectionCap, "c0") === sectionCap,
  "duplicateSection at the section cap is a no-op");
check(insertSectionFromPreset(sectionCap, "intro", "c0") === sectionCap,
  "insertSectionFromPreset at the section cap is a no-op");

// One slot left: adding keeps every existing section.
const sectionFill = normaliseSong({
  name: "Section fill",
  sections: Array.from({ length: 63 }, (_, index) => ({
    id: `f${index}`, name: `F${index}`, bars: 1,
  })),
});
check(canAddSongSection(sectionFill, 1), "one section slot is allowed");
const sectionFull = addSection(sectionFill, { name: "Last", bars: 1 });
eq(sectionFull.sections.length, 64, "filling the last section slot");
eq(sectionFull.sections.slice(0, 63).map((section) => section.id),
  sectionFill.sections.map((section) => section.id),
  "filling the section cap keeps every existing section");

// 512 total bars in 33 sections: the bar cap, with room under the section cap.
const barCap = normaliseSong({
  name: "Bar cap",
  sections: [
    ...Array.from({ length: 31 }, (_, index) => ({
      id: `b${index}`, name: `B${index}`, bars: 16,
    })),
    { id: "twelve", name: "Twelve", bars: 12 },
    { id: "four", name: "Four", bars: 4 },
  ],
});
eq(totalBars(barCap), 512, "bar cap fixture");
check(!canAddSongSection(barCap, 1), "bar cap predicate refuses a new section");
check(!canSetSectionBars(barCap, "four", 8), "bar cap predicate refuses a longer section");
check(addSection(barCap, { name: "Extra", bars: 1 }) === barCap,
  "addSection at the bar cap is a no-op");
check(duplicateSection(barCap, "four") === barCap,
  "duplicateSection at the bar cap is a no-op");
check(insertSectionFromPreset(barCap, "intro", "b0") === barCap,
  "insertSectionFromPreset at the bar cap is a no-op");
eq(barCap.sections[barCap.sections.length - 1].id, "four",
  "a refused preset insert does not move the last section");
check(setSectionBars(barCap, "four", 8) === barCap,
  "setSectionBars past the bar cap is a no-op");
eq(setSectionBars(barCap, "four", 2).sections.find((section) => section.id === "four").bars, 2,
  "shrinking a section stays allowed");
check(canSetSectionBars(barCap, "four", 2), "shrink predicate allows");

// 508 bars: adding a 4-bar section lands exactly on 512 without dropping one.
const barFill = normaliseSong({
  name: "Bar fill",
  sections: [
    ...Array.from({ length: 31 }, (_, index) => ({
      id: `p${index}`, name: `P${index}`, bars: 16,
    })),
    { id: "twelve", name: "Twelve", bars: 12 },
  ],
});
check(canAddSongSection(barFill, 4), "the last 4 bars are allowed");
const barFull = addSection(barFill, { name: "Last", bars: 4 });
eq(totalBars(barFull), 512, "filling the last four bars");
eq(barFull.sections.length, 33, "the last four bars add one section");
eq(barFull.sections.slice(0, 32).map((section) => section.id),
  barFill.sections.map((section) => section.id),
  "filling the bar cap keeps every existing section");

// --- normaliseSong --------------------------------------------------------

eq(normaliseSong(null), null, "normaliseSong rejects null");
eq(normaliseSong("nope"), null, "normaliseSong rejects a string");
eq(normaliseSong([]), null, "normaliseSong rejects an array");

const dirty = normaliseSong({
  name: "   ",
  keyRoot: 99,
  keyScale: "dorian",
  bpm: 900,
  numerator: 0,
  denominator: 3,
  sections: [
    { id: "bad id!", name: "", bars: 3, snippetId: -4, recordedBpm: 5, recordedBars: 99,
      chords: [{ bar: 0, symbol: "C" }, { bar: 99, symbol: "G" }] },
    { id: "dup", name: "Dup", bars: 1 },
    { id: "dup", name: "Dup 2", bars: 1 },
  ],
});
eq(dirty.name, "Untitled song", "normalise name fallback");
eq(dirty.keyRoot, 11, "normalise key root");
eq(dirty.keyScale, "major", "normalise scale");
eq(dirty.bpm, 300, "normalise bpm");
eq(dirty.numerator, 1, "normalise numerator");
eq(dirty.denominator, 4, "normalise denominator");
eq(dirty.sections[0].bars, 2, "normalise section bars");
eq(dirty.sections[0].name, "Section 1", "normalise section name");
eq(dirty.sections[0].lyrics, "", "normalise absent lyrics to empty");
eq(dirty.sections[0].snippetId, 0, "normalise negative snippet id");
eq(dirty.sections[0].recordedBpm, 20, "normalise recorded bpm");
eq(dirty.sections[0].recordedBars, 16, "normalise recorded bars");
eq(dirty.sections[0].chords.length, 1, "normalise drops out-of-range chords");
check(dirty.sections[1].id !== dirty.sections[2].id, "normalise duplicate section ids");

const lyrical = normaliseSong({
  name: "Lyrical",
  sections: [
    { id: "a", name: "Verse", bars: 8, lyrics: "hold the line\nuntil the chorus" },
    { id: "b", name: "Chorus", bars: 8, lyrics: "x".repeat(2100) },
    { id: "c", name: "Bridge", bars: 8 },
  ],
});
eq(lyrical.sections[0].lyrics, "hold the line\nuntil the chorus", "normalise keeps lyric lines");
eq(lyrical.sections[1].lyrics.length, 2000, "normalise caps lyrics at 2000");
eq(lyrical.sections[2].lyrics, "", "normalise absent lyrics to empty");

const capped = normaliseSong({
  name: "Capped",
  sections: Array.from({ length: 64 }, (_, index) => ({
    id: `s${index}`,
    name: `S${index}`,
    bars: 16,
  })),
});
let cappedBars = 0;
for (const section of capped.sections) cappedBars += section.bars;
check(cappedBars <= 512, "normalise total bar cap");
check(capped.sections.length <= 64, "normalise section cap");

// --- Ids ------------------------------------------------------------------

const id = newSongId();
check(id.length > 0 && id.length <= 32, "new song id length");
check(/^[A-Za-z0-9_-]+$/.test(id), "new song id charset");
check(newSongId() !== newSongId(), "new song ids differ");

// --- Link picker (0068 P0) ------------------------------------------------

const linkSnippets = [
  { id: 3, name: "Old loop", key: "Am7", comments: "", createdAt: "2026-01-01T10:00:00Z" },
  { id: 9, name: "New take", key: "C", comments: "chorus idea", createdAt: "2026-11-26T14:00:00Z" },
  { id: 4, name: "Same moment A", key: "G", comments: "", createdAt: "2026-06-01T10:00:00Z" },
  { id: 7, name: "Same moment B", key: "D", comments: "", createdAt: "2026-06-01T10:00:00Z" },
  { id: 2, name: "No date", key: "E", comments: "", createdAt: "" },
];
eq(songLinkOptions(linkSnippets).map((snippet) => snippet.id), [9, 7, 4, 3, 2],
  "link picker newest first, id tie-break");
eq(songLinkOptions(linkSnippets, "CHORUS").map((snippet) => snippet.id), [9],
  "link picker query matches comments case-insensitively");
eq(songLinkOptions(linkSnippets, "am7").map((snippet) => snippet.id), [3],
  "link picker query matches key");
eq(songLinkOptions(linkSnippets, "new").map((snippet) => snippet.id), [9],
  "link picker query matches name");
eq(songLinkOptions(linkSnippets, "zzz"), [], "link picker no match");
eq(songLinkOptions(null), [], "link picker tolerates a missing list");

const manySnippets = Array.from({ length: 45 }, (_, index) => ({
  id: index + 1,
  name: `Take ${index + 1}`,
  createdAt: new Date(Date.UTC(2026, 0, 1, 0, index)).toISOString(),
}));
eq(songLinkOptions(manySnippets).length, 45, "link picker has no 40-item cap");
eq(songLinkOptions(manySnippets)[0].id, 45, "link picker newest of 45 is first");

// --- Song takes v2 (0068) -------------------------------------------------

const withTakes = normaliseSong({
  id: "takesong",
  name: "Take song",
  version: 2,
  sections: [{
    id: "s1", name: "Verse", bars: 4,
    takes: [
      { id: "t1", file: "takes/s1-t1.wav", lengthSamples: 96000, sampleRate: 48000,
        bars: 4, recordedBpm: 120, createdAt: "2026-11-26T10:00:00Z" },
      { id: "t1", file: "takes/s1-t2.wav", lengthSamples: 48000, sampleRate: 48000,
        bars: 2, recordedBpm: 0 },
      { id: "bad", file: "../escape.wav", lengthSamples: 10, sampleRate: 48000 },
    ],
    activeTakeId: "gone",
  }],
});
eq(withTakes.version, 2, "normaliseSong writes version 2");
eq(withTakes.sections[0].takes.map((take) => take.id), ["t1", "t2"],
  "takes sanitise duplicate ids and unsafe files");
eq(withTakes.sections[0].activeTakeId, "t1", "takes fall back to the first active");
eq(activeTake(withTakes.sections[0])?.file, "takes/s1-t1.wav", "activeTake returns the selected take");
eq(takeDurationSeconds(withTakes.sections[0].takes[0]), 2, "take duration from samples/rate");
eq(songTakeCoverage(withTakes), { sections: 1, withTakes: 1 }, "take coverage");

const noTakes = normaliseSong({ name: "Empty", sections: [{ id: "s1", name: "Intro", bars: 4 }] });
eq(noTakes.sections[0].takes, [], "absent takes normalise to empty");
eq(noTakes.sections[0].activeTakeId, "", "empty section has no active take");
eq(songTakeCoverage(noTakes), { sections: 1, withTakes: 0 }, "no coverage");

const duplicated = duplicateSection(withTakes, "s1");
eq(duplicated.sections.length, 2, "duplicateSection adds a section");
eq(duplicated.sections[1].takes, [], "duplicateSection does not copy audio");
eq(duplicated.sections[1].name, "Verse copy", "duplicateSection names the copy");
check(duplicated.sections[1].id !== "s1", "duplicateSection gives a new id");

const legacyV1 = normaliseSong({ version: 1, name: "Old", sections: [
  { id: "s1", name: "Intro", bars: 4, snippetId: 7, recordedBpm: 118, recordedBars: 4 },
] });
eq(legacyV1.sections[0].takes, [], "v1 section has no takes");
eq(legacyV1.sections[0].snippetId, 7, "v1 legacy link survives");
eq(legacyV1.version, 2, "v1 payload normalises to version 2");if (failures === 0) {
  console.log("ok   SongModel: all song-builder checks passed");
  process.exit(0);
}

console.error(`FAIL SongModel: ${failures} check(s) failed`);
process.exit(1);
