import { useMemo } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { GM_DRUM_HINTS, NOTE_NAMES, ROLL_SCALES, formatMidiNote } from "./jamConstants";

export function JamPianoRoll({
  lane,
  laneIdx,
  pattern: pat,
  polyNotes,
  stepPage,
  activePattern,
  running,
  currentStep,
  isRecArmed,
  rollRootPc,
  rollScaleId,
  pianoRollBaseNote,
  pianoRollBrushLen,
  rollDrag,
  setRollRootPc,
  setRollScaleId,
  setPianoRollBaseNote,
  setPianoRollBrushLen,
  setRollDrag,
  onClose,
}) {
  const pageStart = stepPage * 16;
  const rollScaleSet = useMemo(() => {
    const def = ROLL_SCALES.find((s) => s.id === rollScaleId);
    if (!def || def.intervals.length === 0) return null;
    return new Set(def.intervals.map((iv) => (rollRootPc + iv) % 12));
  }, [rollRootPc, rollScaleId]);

  return (
    <div className="jam-piano-roll">
      <div className="jam-sound-finder-head">
        <span className="jam-sound-finder-title">
          Piano Roll · {lane.name} · Bar {stepPage + 1} (drag cells to extend/shorten)
        </span>
        <div className="jam-sound-finder-banks">
          <select
            className="jam-roll-select"
            value={rollRootPc}
            onChange={(e) => setRollRootPc(Number(e.target.value))}
            title="Scale root key"
            aria-label="Piano roll key"
          >
            {NOTE_NAMES.map((name, pc) => (
              <option key={name} value={pc}>{name}</option>
            ))}
          </select>
          <select
            className="jam-roll-select jam-roll-scale-select"
            value={rollScaleId}
            onChange={(e) => setRollScaleId(e.target.value)}
            title="Highlight notes in scale"
            aria-label="Piano roll scale"
          >
            {ROLL_SCALES.map((sc) => (
              <option key={sc.id} value={sc.id}>{sc.label}</option>
            ))}
          </select>
          <span className="jam-roll-label">Oct</span>
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => setPianoRollBaseNote((n) => Math.max(12, n - 12))}
          >
            −
          </button>
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => setPianoRollBaseNote((n) => Math.min(96, n + 12))}
          >
            +
          </button>
          <span className="jam-roll-label">Len</span>
          {[1, 2, 4, 8].map((len) => (
            <button
              key={len}
              type="button"
              className={`stage-mini-btn ${pianoRollBrushLen === len ? "is-learning" : ""}`}
              onClick={() => setPianoRollBrushLen(len)}
              title={`Default note length on click (${len} step${len > 1 ? "s" : ""})`}
            >
              {len}
            </button>
          ))}
          <button
            type="button"
            className={`stage-mini-btn ${isRecArmed ? "is-danger is-confirm" : ""}`}
            onClick={() => emit(FRONTEND_EVENTS.jamSetRecordLane, {
              lane: isRecArmed ? -1 : laneIdx,
            })}
          >
            {isRecArmed ? "● Recording MIDI" : "● Rec MIDI"}
          </button>
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => onClose()}
          >
            Done
          </button>
        </div>
      </div>

      <div className="jam-roll-grid-wrap">
        {Array.from({ length: 24 }, (_, rowIdx) => {
          const midiNote = pianoRollBaseNote + (23 - rowIdx);
          if (midiNote < 0 || midiNote > 127) return null;
          const pc = midiNote % 12;
          const isBlack = pc === 1 || pc === 3 || pc === 6 || pc === 8 || pc === 10;
          const isRootC = pc === 0;
          const inScale = rollScaleSet ? rollScaleSet.has(pc) : false;
          const isScaleRoot = rollScaleSet ? pc === rollRootPc : false;
          const outOfScale = Boolean(rollScaleSet && !inScale);
          const drumHint = GM_DRUM_HINTS[midiNote];
          const rowNotes = polyNotes.filter((n) => n.note === midiNote);
          const dragOnRow = rollDrag && rollDrag.lane === laneIdx && rollDrag.note === midiNote
            ? rollDrag : null;

          return (
            <div
              key={midiNote}
              className={`jam-roll-row ${isBlack ? "is-black" : ""} ${isRootC ? "is-c" : ""} ${isScaleRoot ? "is-scale-root" : ""} ${inScale ? "is-in-scale" : ""} ${outOfScale ? "is-out-scale" : ""}`}
            >
              <button
                type="button"
                className={`jam-roll-key ${isBlack ? "is-black" : ""} ${isScaleRoot ? "is-scale-root" : ""}`}
                onClick={() => emit(FRONTEND_EVENTS.jamPreviewNote, {
                  lane: laneIdx, note: midiNote, velocity: 110,
                })}
                title={`Audition ${formatMidiNote(midiNote)} (#${midiNote})${drumHint ? ` · ${drumHint}` : ""}`}
              >
                <span className="jam-roll-key-note">{formatMidiNote(midiNote)}</span>
                {drumHint ? (
                  <span className="jam-roll-key-hint">{drumHint}</span>
                ) : isScaleRoot ? (
                  <span className="jam-roll-key-root">ROOT</span>
                ) : inScale ? (
                  <span className="jam-roll-key-dot" aria-hidden="true">·</span>
                ) : null}
              </button>
              <div className="jam-roll-cells">
                {Array.from({ length: 16 }, (_, colIdx) => {
                  const stepIdx = pageStart + colIdx;
                  const patLen = pat.lengthSteps || 16;
                  const inRange = stepIdx < patLen;
                  const isPlayhead = running && (currentStep % patLen) === stepIdx;
                  const exactNote = rowNotes.find((n) => n.step === stepIdx);
                  const heldByNote = !exactNote && rowNotes.find(
                    (n) => stepIdx > n.step && stepIdx < n.step + (n.lengthSteps || 1),
                  );
                  const coveringNote = exactNote || heldByNote;

                  // Live preview while dragging to draw or resize.
                  const isDragCovered = dragOnRow
                    && stepIdx >= dragOnRow.startStep
                    && stepIdx < dragOnRow.startStep + dragOnRow.curLen;
                  const isDragStart = dragOnRow && stepIdx === dragOnRow.startStep;
                  const isResizingThisNote = dragOnRow
                    && dragOnRow.mode === "resize"
                    && coveringNote
                    && coveringNote.step === dragOnRow.startStep;

                  const showStart = isDragStart || (!isResizingThisNote && Boolean(exactNote));
                  const showHeld = (isDragCovered && !isDragStart)
                    || (!isResizingThisNote && Boolean(heldByNote));
                  const noteEndStep = isDragCovered
                    ? dragOnRow.startStep + dragOnRow.curLen - 1
                    : (coveringNote && !isResizingThisNote
                        ? coveringNote.step + (coveringNote.lengthSteps || 1) - 1
                        : -1);
                  const isEnd = (showStart || showHeld) && stepIdx === noteEndStep;

                  return (
                    <button
                      key={colIdx}
                      type="button"
                      disabled={!inRange}
                      className={`jam-roll-cell ${showStart ? "is-start" : ""} ${showHeld ? "is-held" : ""} ${isEnd ? "is-end" : ""} ${isPlayhead ? "is-head" : ""} ${colIdx % 4 === 0 ? "is-beat" : ""}`}
                      onPointerDown={(e) => {
                        if (!inRange || e.button !== 0) return;
                        e.preventDefault();
                        if (coveringNote) {
                          setRollDrag({
                            lane: laneIdx,
                            pattern: activePattern,
                            note: midiNote,
                            startStep: coveringNote.step,
                            curLen: Math.max(1, stepIdx - coveringNote.step + 1),
                            mode: "resize",
                            clickedStart: Boolean(exactNote),
                            moved: !exactNote,
                          });
                        } else {
                          setRollDrag({
                            lane: laneIdx,
                            pattern: activePattern,
                            note: midiNote,
                            startStep: stepIdx,
                            curLen: 1,
                            mode: "draw",
                            clickedStart: false,
                            moved: false,
                          });
                        }
                      }}
                      onPointerEnter={() => {
                        if (!rollDrag || !inRange) return;
                        if (rollDrag.lane !== laneIdx || rollDrag.note !== midiNote) return;
                        const nextLen = Math.max(1, Math.min(patLen - rollDrag.startStep, stepIdx - rollDrag.startStep + 1));
                        setRollDrag((prev) => (prev
                          ? { ...prev, curLen: nextLen, moved: true }
                          : null));
                      }}
                      title={`${formatMidiNote(midiNote)}${drumHint ? ` (${drumHint})` : ""} · Step ${stepIdx + 1} — drag right/left to extend or shorten`}
                    />
                  );
                })}
              </div>
            </div>
          );
        })}
      </div>
    </div>
  );
}
