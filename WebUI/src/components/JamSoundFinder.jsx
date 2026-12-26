import { GM_DRUM_HINTS, SOUND_FINDER_BANKS, formatMidiNote } from "./jamConstants";

export function JamSoundFinder({
  lane,
  soundFinderBank,
  setSoundFinderBank,
  onSelectNote,
  onClose,
}) {
  const bankStart = SOUND_FINDER_BANKS[soundFinderBank]?.start ?? 36;

  return (
    <div className="jam-sound-finder">
      <div className="jam-sound-finder-head">
        <span className="jam-sound-finder-title">
          Sound Finder · {lane.name} (click any pad to audition &amp; select)
        </span>
        <div className="jam-sound-finder-banks">
          {SOUND_FINDER_BANKS.map((bank, bIdx) => (
            <button
              key={bank.label}
              type="button"
              className={`stage-mini-btn ${soundFinderBank === bIdx ? "is-learning" : ""}`}
              onClick={() => setSoundFinderBank(bIdx)}
            >
              {bank.label}
            </button>
          ))}
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => onClose()}
          >
            Done
          </button>
        </div>
      </div>
      <div className="jam-sound-finder-grid">
        {Array.from({ length: 24 }, (_, k) => {
          const midiNote = bankStart + k;
          if (midiNote > 127) return null;
          const selected = Number(lane.defaultNote) === midiNote;
          const hint = GM_DRUM_HINTS[midiNote];
          return (
            <button
              key={midiNote}
              type="button"
              className={`jam-sound-pad ${selected ? "is-selected" : ""}`}
              onClick={() => onSelectNote(midiNote)}
              title={`MIDI ${midiNote} (${formatMidiNote(midiNote)})${hint ? ` · ${hint}` : ""}`}
            >
              <span className="jam-sound-pad-note">{formatMidiNote(midiNote)}</span>
              <span className="jam-sound-pad-hint">{hint || `#${midiNote}`}</span>
            </button>
          );
        })}
      </div>
    </div>
  );
}
