export const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];

export const ROLL_SCALES = [
  { id: "off",            label: "Scale: Off",       intervals: [] },
  { id: "minor",          label: "Natural Minor",    intervals: [0, 2, 3, 5, 7, 8, 10] },
  { id: "major",          label: "Major",            intervals: [0, 2, 4, 5, 7, 9, 11] },
  { id: "dorian",         label: "Dorian",           intervals: [0, 2, 3, 5, 7, 9, 10] },
  { id: "phrygian",       label: "Phrygian",         intervals: [0, 1, 3, 5, 7, 8, 10] },
  { id: "harmonicMinor",  label: "Harmonic Minor",   intervals: [0, 2, 3, 5, 7, 8, 11] },
  { id: "minorPent",      label: "Minor Pentatonic", intervals: [0, 3, 5, 7, 10] },
  { id: "majorPent",      label: "Major Pentatonic", intervals: [0, 2, 4, 7, 9] },
  { id: "blues",          label: "Blues",            intervals: [0, 3, 5, 6, 7, 10] },
];

// Standard General MIDI drum note hints (many drum VSTs like PLAY / Kontakt /
// Battery follow or cluster around these octaves).
export const GM_DRUM_HINTS = {
  35: "Kick 2",
  36: "Kick",
  37: "Rim",
  38: "Snare",
  39: "Clap",
  40: "E-Snare",
  41: "Lo Tom",
  42: "Cl Hat",
  43: "Fl Tom",
  44: "Pd Hat",
  45: "Mid Tom",
  46: "Op Hat",
  47: "Hi-Mid",
  48: "Hi Tom",
  49: "Crash",
  50: "Hi Tom",
  51: "Ride",
  52: "China",
  53: "Bell",
  54: "Tamb",
  55: "Splash",
  56: "Cowbell",
  57: "Crash 2",
  60: "Hi Bongo",
  61: "Lo Bongo",
  62: "Conga",
  64: "Lo Conga",
};

export const SOUND_FINDER_BANKS = [
  { label: "C0–B1", start: 12 },
  { label: "C1–B2 (Drums)", start: 24 },
  { label: "C2–B3", start: 36 },
  { label: "C3–B4", start: 48 },
  { label: "C4–B5", start: 60 },
  { label: "C5–B6", start: 72 },
];

export function formatMidiNote(n) {
  const clamped = Math.max(0, Math.min(127, Number(n) || 36));
  const octave = Math.floor(clamped / 12) - 1;
  return `${NOTE_NAMES[clamped % 12]}${octave}`;
}
