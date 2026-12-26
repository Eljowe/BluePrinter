import { useEffect, useMemo, useRef, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { GM_DRUM_HINTS, NOTE_NAMES, ROLL_SCALES, formatMidiNote } from "./jamConstants";

const NOTE_POPOVER_W = 248;
const NOTE_POPOVER_H = 248;

function clampPopoverValue(value, lo, hi) {
  return Math.max(lo, Math.min(value, Math.max(lo, hi)));
}

// Convert a cursor position to layout coordinates inside `container`
// (undoing the UiScale transform via the rect/offsetWidth ratio) and clamp
// the popover inside both the container and the visible viewport, flipping
// to the left/above the cursor when it would overflow. Shared with the
// Step Inspector in JamMode.jsx.
export function clampJamPopoverPosition(clientX, clientY, container, width, height) {
  if (!container) return { x: 12, y: 12 };
  const rect = container.getBoundingClientRect();
  const scale = (rect.width / container.offsetWidth) || 1;
  const localX = (clientX - rect.left) / scale;
  const localY = (clientY - rect.top) / scale;
  const visLeft = -rect.left / scale;
  const visTop = -rect.top / scale;
  const visRight = visLeft + (window.innerWidth || rect.width) / scale;
  const visBottom = visTop + (window.innerHeight || rect.height) / scale;
  const boundRight = Math.min(visRight, container.offsetWidth);
  const boundBottom = Math.min(visBottom, container.offsetHeight);
  let x = localX + 12;
  if (x + width > boundRight - 8) x = localX - width - 12;
  let y = localY + 12;
  if (y + height > boundBottom - 8) y = localY - height - 12;
  return {
    x: Math.round(clampPopoverValue(x, visLeft + 8, boundRight - width - 8)),
    y: Math.round(clampPopoverValue(y, visTop + 8, boundBottom - height - 8)),
  };
}

export function JamPianoRoll({
  lane,
  laneIdx,
  pattern: pat,
  polyNotes,
  stepPage,
  setStepPage,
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
  // Right-click Note Inspector: { note, startStep, velocity, lengthSteps, x, y }
  // anchored to the note's identity so edits read the live (backend-echoed)
  // velocity/length from polyNotes, falling back to the open-time snapshot.
  const [inspector, setInspector] = useState(null);
  // Scale Lock: while on (and a scale is selected), out-of-scale rows reject
  // click/drag note creation so no accidental out-of-key notes land.
  const [scaleLock, setScaleLock] = useState(false);
  const rollRef = useRef(null);
  const popRef = useRef(null);
  const liveInspectorNote = inspector
    ? polyNotes.find((n) => n.note === inspector.note && n.step === inspector.startStep)
    : null;

  const rollScaleSet = useMemo(() => {
    const def = ROLL_SCALES.find((s) => s.id === rollScaleId);
    if (!def || def.intervals.length === 0) return null;
    return new Set(def.intervals.map((iv) => (rollRootPc + iv) % 12));
  }, [rollRootPc, rollScaleId]);

  // Chromatic/"off" (no scale set) has nothing to lock to.
  const isScaleLocked = scaleLock && Boolean(rollScaleSet);
  const copyDstBar = (stepPage + 1) % 4;

  // Close the inspector once its note is gone (deleted elsewhere).
  useEffect(() => {
    if (inspector && !liveInspectorNote) setInspector(null);
  }, [inspector, liveInspectorNote]);

  // Close on Escape (capture phase, ahead of JamMode's own Escape chain so
  // it closes the popover instead of the whole roll), outside pointerdown,
  // or a right-click elsewhere. Right-clicks on another note close here
  // (capture) and then reopen on that note from the cell handler.
  useEffect(() => {
    if (!inspector) return undefined;
    const onPointerDown = (e) => {
      if (!popRef.current?.contains(e.target)) setInspector(null);
    };
    const onKeyDown = (e) => {
      if (e.key !== "Escape") return;
      e.preventDefault();
      e.stopPropagation();
      setInspector(null);
    };
    document.addEventListener("pointerdown", onPointerDown, true);
    document.addEventListener("contextmenu", onPointerDown, true);
    window.addEventListener("keydown", onKeyDown, true);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown, true);
      document.removeEventListener("contextmenu", onPointerDown, true);
      window.removeEventListener("keydown", onKeyDown, true);
    };
  }, [inspector]);

  const patLen = pat.lengthSteps || 16;
  const inspectorMaxLen = inspector ? Math.max(1, patLen - inspector.startStep) : 1;
  const inspectorVelocity = inspector
    ? Math.max(1, Math.min(127, Math.round(Number(liveInspectorNote?.velocity ?? inspector.velocity) || 100)))
    : 100;
  const inspectorLength = inspector
    ? Math.max(1, Math.min(inspectorMaxLen, Math.round(Number(liveInspectorNote?.lengthSteps ?? inspector.lengthSteps) || 1)))
    : 1;

  const emitInspectorNote = (patch) => {
    if (!inspector) return;
    emit(FRONTEND_EVENTS.jamSetPolyNote, {
      lane: laneIdx,
      pattern: activePattern,
      step: inspector.startStep,
      note: inspector.note,
      lengthSteps: patch.lengthSteps ?? inspectorLength,
      velocity: patch.velocity ?? inspectorVelocity,
    });
  };

  return (
    <div className="jam-piano-roll" ref={rollRef}>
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
          {[1, 2, 4, 8, 16].map((len) => (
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
            className={`stage-mini-btn ${isScaleLocked ? "is-learning" : ""}`}
            disabled={!rollScaleSet}
            aria-pressed={isScaleLocked}
            onClick={() => setScaleLock((v) => !v)}
            title={rollScaleSet
              ? (isScaleLocked
                ? "Scale Lock on — out-of-scale rows reject new notes (click to unlock)"
                : "Scale Lock — block notes outside the selected scale")
              : "Scale Lock needs a scale (currently Chromatic/Off)"}
          >
            {isScaleLocked ? "🔒 Key" : "Lock"}
          </button>
          <button
            type="button"
            className="stage-mini-btn"
            onClick={() => {
              emit(FRONTEND_EVENTS.jamCopyBar, {
                lane: laneIdx,
                pattern: activePattern,
                srcBar: stepPage,
                dstBar: copyDstBar,
              });
              setStepPage?.(copyDstBar);
            }}
            title={`Copy Bar ${stepPage + 1} to Bar ${copyDstBar + 1} and switch to it`}
          >
            {`Copy → B${copyDstBar + 1}`}
          </button>
          <span className="jam-roll-label">Transpose</span>
          {[-12, -1, 1, 12].map((semitones) => (
            <button
              key={semitones}
              type="button"
              className="stage-mini-btn"
              onClick={() => emit(FRONTEND_EVENTS.jamTransposePattern, {
                lane: laneIdx,
                pattern: activePattern,
                semitones,
              })}
              title={`Transpose pattern ${semitones > 0 ? "+" : ""}${semitones} semitones`}
            >
              {semitones > 0 ? `+${semitones}` : `−${Math.abs(semitones)}`}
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
                {isScaleRoot ? (
                  <span className="jam-roll-key-root">ROOT</span>
                ) : drumHint ? (
                  <span className="jam-roll-key-hint">{drumHint}</span>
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
                  // Velocity fraction for the uniform opacity floor + bottom
                  // velocity strip (CSS --note-vel); drag previews use the
                  // velocity the commit in JamMode will apply (105).
                  const cellVelocity = Math.max(1, Math.min(127,
                    Math.round(Number(coveringNote?.velocity ?? dragOnRow?.velocity ?? 105) || 105)));
                  const velFrac = cellVelocity / 127;

                  return (
                    <button
                      key={colIdx}
                      type="button"
                      disabled={!inRange}
                      style={(showStart || showHeld) ? { "--note-vel": velFrac.toFixed(3) } : undefined}
                      className={`jam-roll-cell ${showStart ? "is-start" : ""} ${showHeld ? "is-held" : ""} ${isEnd ? "is-end" : ""} ${isPlayhead ? "is-head" : ""} ${colIdx % 4 === 0 ? "is-beat" : ""} ${isScaleLocked && outOfScale ? "is-scale-locked" : ""}`}
                      onContextMenu={(e) => {
                        if (!inRange || !coveringNote) return;
                        e.preventDefault();
                        const pos = clampJamPopoverPosition(e.clientX, e.clientY, rollRef.current, NOTE_POPOVER_W, NOTE_POPOVER_H);
                        setInspector({
                          note: midiNote,
                          startStep: coveringNote.step,
                          velocity: coveringNote.velocity ?? 100,
                          lengthSteps: coveringNote.lengthSteps ?? 1,
                          x: pos.x,
                          y: pos.y,
                        });
                      }}
                      onPointerDown={(e) => {
                        if (!inRange || e.button !== 0) return;
                        if (isScaleLocked && outOfScale) return;
                        e.preventDefault();
                        if (coveringNote) {
                          setRollDrag({
                            lane: laneIdx,
                            pattern: activePattern,
                            note: midiNote,
                            startStep: coveringNote.step,
                            curLen: Math.max(1, stepIdx - coveringNote.step + 1),
                            mode: "resize",
                            velocity: coveringNote.velocity ?? 105,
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
                      title={`${formatMidiNote(midiNote)}${drumHint ? ` (${drumHint})` : ""} · Step ${stepIdx + 1} — drag right/left to extend or shorten${coveringNote ? " · Right-click for note inspector" : ""}${isScaleLocked && outOfScale ? " · Out of scale (Scale Lock)" : ""}`}
                    />
                  );
                })}
              </div>
            </div>
          );
        })}
      </div>

      {inspector ? (
        <div
          ref={popRef}
          className="jam-popover"
          role="dialog"
          aria-label={`Note inspector ${formatMidiNote(inspector.note)} step ${inspector.startStep + 1}`}
          style={{ left: inspector.x, top: inspector.y }}
          onContextMenu={(e) => e.preventDefault()}
        >
          <div className="jam-pop-head">
            <span className="jam-pop-title">
              {formatMidiNote(inspector.note)}
              {GM_DRUM_HINTS[inspector.note] ? ` · ${GM_DRUM_HINTS[inspector.note]}` : ""}
              {` · Step ${inspector.startStep + 1}`}
            </span>
            <button
              type="button"
              className="stage-mini-btn jam-pop-close"
              onClick={() => setInspector(null)}
              aria-label="Close note inspector"
              title="Close (Esc)"
            >
              ×
            </button>
          </div>

          <div className="jam-pop-row">
            <span className="jam-pop-label" id="jam-note-vel-label">Velocity</span>
            <input
              type="range"
              className="jam-pop-slider"
              min={1}
              max={127}
              value={inspectorVelocity}
              onChange={(e) => emitInspectorNote({ velocity: Number(e.target.value) })}
              aria-labelledby="jam-note-vel-label"
              aria-valuetext={`${inspectorVelocity} of 127`}
            />
            <span className="jam-pop-value">{inspectorVelocity}</span>
          </div>
          <div className="jam-pop-chips" role="group" aria-label="Velocity presets">
            {[{ label: "Soft 55", value: 55 }, { label: "Med 95", value: 95 }, { label: "Hard 127", value: 127 }].map((preset) => (
              <button
                key={preset.value}
                type="button"
                className={`stage-mini-btn ${inspectorVelocity === preset.value ? "is-learning" : ""}`}
                onClick={() => emitInspectorNote({ velocity: preset.value })}
                title={`Set velocity ${preset.value}`}
              >
                {preset.label}
              </button>
            ))}
          </div>

          <div className="jam-pop-row">
            <span className="jam-pop-label" id="jam-note-len-label">Length</span>
            <button
              type="button"
              className="stage-mini-btn"
              disabled={inspectorLength <= 1}
              onClick={() => emitInspectorNote({ lengthSteps: Math.max(1, inspectorLength - 1) })}
              aria-label="Shorten note by one step"
              title="Shorten by 1 step"
            >
              −
            </button>
            <span className="jam-pop-value jam-pop-stepvalue">
              {inspectorLength} step{inspectorLength > 1 ? "s" : ""}
            </span>
            <button
              type="button"
              className="stage-mini-btn"
              disabled={inspectorLength >= inspectorMaxLen}
              onClick={() => emitInspectorNote({ lengthSteps: Math.min(inspectorMaxLen, inspectorLength + 1) })}
              aria-label="Lengthen note by one step"
              title="Lengthen by 1 step"
            >
              +
            </button>
          </div>
          <div className="jam-pop-chips" role="group" aria-labelledby="jam-note-len-label">
            {[1, 2, 4, 8, 16].map((len) => (
              <button
                key={len}
                type="button"
                className={`stage-mini-btn ${inspectorLength === len ? "is-learning" : ""}`}
                onClick={() => emitInspectorNote({ lengthSteps: Math.min(len, inspectorMaxLen) })}
                title={`Set length ${Math.min(len, inspectorMaxLen)} step${Math.min(len, inspectorMaxLen) > 1 ? "s" : ""}`}
              >
                {len}
              </button>
            ))}
          </div>

          <div className="jam-pop-actions">
            <button
              type="button"
              className="stage-mini-btn"
              onClick={() => emit(FRONTEND_EVENTS.jamPreviewNote, {
                lane: laneIdx, note: inspector.note, velocity: inspectorVelocity,
              })}
              title={`Audition ${formatMidiNote(inspector.note)} at velocity ${inspectorVelocity}`}
            >
              ▶ Audition
            </button>
            <button
              type="button"
              className="stage-mini-btn is-danger"
              onClick={() => {
                emit(FRONTEND_EVENTS.jamTogglePolyNote, {
                  lane: laneIdx,
                  pattern: activePattern,
                  step: inspector.startStep,
                  note: inspector.note,
                });
                setInspector(null);
              }}
              title="Delete this note"
            >
              Delete
            </button>
          </div>
        </div>
      ) : null}
    </div>
  );
}
