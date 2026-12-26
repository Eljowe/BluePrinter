import { chordAtBar } from "../songModel";

const CHORD_ROWS = 8;

export function SongChordGrid({
  section,
  templates,
  diatonicChords,
  borrowedChords,
  pickerChord,
  chordPicker,
  setChordPicker,
  fillOpen,
  setFillOpen,
  selectedIndex,
  currentSectionIndex,
  currentChordBar,
  onChooseChord: chooseChord,
  onClearChord: clearChord,
  onFillTemplate,
}) {
  return (
    <>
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
                onClick={() => onFillTemplate(template)}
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
    </>
  );
}
