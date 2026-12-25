import { useEffect, useRef, useState } from "react";
import { Waveform } from "./Waveform";
import { Knob } from "./controls";
import { PianoRoll } from "./PianoRoll";
import { formatDate, formatTime, SNIPPET_COLORS, snippetColor } from "../utils";
import { FRONTEND_EVENTS, emit } from "../bridge";
import {
  IconAnalyze,
  IconArrowDown,
  IconChevronDown,
  IconChevronUp,
  IconExternal,
  IconPlay,
  IconSave,
  IconStop,
  IconTrash,
  IconX,
} from "./icons";

export function SnippetCard({
  snippet,
  tagNames,
  setlists = [],
  selectable = false,
  selected = false,
  onToggleSelect,
  onToggleSnippetSetlist,
  reorderContext,
  isPlaying,
  isPlayingDry = false,
  playPositionSeconds,
  isMelodyPlaying = false,
  loopHasLoop = false,
  onLoadIntoLooper,
}) {
  const [name, setName] = useState(snippet.name ?? "");
  const [comments, setComments] = useState(snippet.comments ?? "");
  const [color, setColor] = useState(snippet.color ?? "");
  const [gainDb, setGainDb] = useState(Number(snippet.gainDb ?? 0));
  const [expanded, setExpanded] = useState(false);
  // `detecting` flips on while an analysis request is in flight
  // and clears when the backend echoes the (possibly empty) result
  // back through the snippet prop. We key it on the snippet id so
  // switching cards doesn't carry the spinner across.
  const [detecting, setDetecting] = useState(false);
  // Two-step delete: the first click arms the button ("Confirm?"), the
  // second commits. Arming auto-disarms after a few seconds.
  const [confirmDelete, setConfirmDelete] = useState(false);
  // Two-step "replace the loop" for Load into looper (0056): only when the
  // looper already holds a loop does the first click arm instead of loading.
  const [confirmLoad, setConfirmLoad] = useState(false);

  // Track the last values we successfully committed so we never
  // skip a commit because the backend echoed the same prop values
  // back before the user finished editing.
  const lastCommitted = useRef({ name: snippet.name ?? "", comments: snippet.comments ?? "" });

  // Only resync from props when this card switches to a different snippet.
  // We deliberately don't resync on every prop change so a user who is
  // actively editing name/comments doesn't get their in-progress text
  // clobbered when the backend echoes the previous value back.
  const lastIdRef = useRef(snippet.id);
  useEffect(() => {
    if (lastIdRef.current !== snippet.id) {
      lastIdRef.current = snippet.id;
      setName(snippet.name ?? "");
      setComments(snippet.comments ?? "");
      setColor(snippet.color ?? "");
      setExpanded(false);
      setDetecting(false);
      lastCommitted.current = { name: snippet.name ?? "", comments: snippet.comments ?? "" };
    }
  }, [snippet.id, snippet.name, snippet.comments]);

  // The backend echoes the persisted trim (including after Normalize)
  // through the snippet prop; mirror it. During a drag the prop does not
  // change until the debounced flush, so this never fights the knob.
  useEffect(() => {
    setGainDb(Number(snippet.gainDb ?? 0));
  }, [snippet.gainDb, snippet.id]);

  const handleColor = (next) => {
    setColor(next);
    emit(FRONTEND_EVENTS.setSnippetColor, { id: snippet.id, color: next });
  };

  const handleFavourite = () => {
    emit(FRONTEND_EVENTS.setSnippetFavourite, { id: snippet.id, favourite: !snippet.favourite });
  };

  const handleGain = (next) => {
    setGainDb(next);
    emit(FRONTEND_EVENTS.setSnippetGain, { id: snippet.id, gainDb: next });
  };

  const handleNormalize = () => {
    emit(FRONTEND_EVENTS.normalizeSnippet, { id: snippet.id });
  };

  // The backend clears `key` immediately on a fresh detect request,
  // so the prop changing from "C major" -> "" signals that detection
  // is running. When it changes back to a value (or stays empty
  // because the detector found nothing) the spinner clears. We also
  // key on `notes` so re-runs that change the note list drop the
  // spinner the same way.
  useEffect(() => {
    setDetecting(false);
  }, [snippet.key, snippet.notes]);

  const commitMeta = () => {
    if (name === lastCommitted.current.name && comments === lastCommitted.current.comments) return;
    emit(FRONTEND_EVENTS.updateSnippet, {
      id: snippet.id,
      name,
      comments,
    });
    lastCommitted.current = { name, comments };
  };

  const handlePlay = () => {
    if (isPlaying) emit(FRONTEND_EVENTS.stopPlayback);
    else emit(FRONTEND_EVENTS.startPlayback, { id: snippet.id });
  };

  // Waveform seeking: click starts playback from that point, drag scrubs.
  // The sample offset is derived from the pointer x within the track (the
  // playhead's 6px inset) so the cursor tracks the waveform, not the border.
  const waveformRef = useRef(null);
  const seekDragging = useRef(false);

  const sampleFromClientX = (clientX) => {
    const el = waveformRef.current;
    const totalSamples = Number(snippet.numSamples) || 0;
    if (!el || totalSamples <= 0) return 0;
    const rect = el.getBoundingClientRect();
    const track = Math.max(1, rect.width - 12);
    const frac = Math.min(1, Math.max(0, (clientX - rect.left - 6) / track));
    return Math.round(frac * Math.max(0, totalSamples - 1));
  };

  const seekToSample = (sample) => {
    if (isPlaying) emit(FRONTEND_EVENTS.setPlaybackPosition, { position: sample });
    else emit(FRONTEND_EVENTS.startPlayback, { id: snippet.id, startSample: sample });
  };

  const handleWavePointerDown = (e) => {
    if (e.button !== 0 || duration <= 0) return;
    e.currentTarget.setPointerCapture?.(e.pointerId);
    seekDragging.current = true;
    seekToSample(sampleFromClientX(e.clientX));
  };

  const handleWavePointerMove = (e) => {
    if (!seekDragging.current) return;
    seekToSample(sampleFromClientX(e.clientX));
  };

  const handleWavePointerUp = (e) => {
    if (!seekDragging.current) return;
    seekDragging.current = false;
    e.currentTarget.releasePointerCapture?.(e.pointerId);
  };

  const handleWaveKeyDown = (e) => {
    const totalSamples = Number(snippet.numSamples) || 0;
    const sampleRate = Number(snippet.sampleRate) || 0;
    if (totalSamples <= 0 || sampleRate <= 0) return;
    const step = Math.max(1, Math.round(sampleRate));
    const current = isPlaying ? Math.round(showPosition * sampleRate) : 0;
    let next = null;
    if (e.key === "ArrowRight") next = current + step;
    else if (e.key === "ArrowLeft") next = current - step;
    else if (e.key === "PageUp") next = current + step * 5;
    else if (e.key === "PageDown") next = current - step * 5;
    else if (e.key === "Home") next = 0;
    else if (e.key === "End") next = totalSamples - 1;
    if (next === null) return;
    e.preventDefault();
    seekToSample(Math.min(totalSamples - 1, Math.max(0, next)));
  };

  useEffect(() => {
    if (!confirmDelete) return undefined;
    const t = setTimeout(() => setConfirmDelete(false), 3500);
    return () => clearTimeout(t);
  }, [confirmDelete]);

  useEffect(() => {
    if (!confirmLoad) return undefined;
    const t = setTimeout(() => setConfirmLoad(false), 3500);
    return () => clearTimeout(t);
  }, [confirmLoad]);

  const handleLoadIntoLooper = () => {
    if (loopHasLoop && !confirmLoad) {
      setConfirmLoad(true);
      return;
    }
    setConfirmLoad(false);
    onLoadIntoLooper?.(snippet.id);
  };

  const handleDelete = () => {
    if (!confirmDelete) {
      setConfirmDelete(true);
      return;
    }
    setConfirmDelete(false);
    emit(FRONTEND_EVENTS.deleteSnippet, { id: snippet.id });
  };

  const handleSave = () => {
    emit(FRONTEND_EVENTS.saveSnippet, { id: snippet.id });
  };

  const handleExport = () => {
    emit(FRONTEND_EVENTS.exportSnippet, { id: snippet.id });
  };

  const handleExportDry = () => {
    emit(FRONTEND_EVENTS.exportSnippetDry, { id: snippet.id });
  };

  const handlePlayDry = () => {
    if (isPlaying && isPlayingDry) emit(FRONTEND_EVENTS.stopPlayback);
    else emit(FRONTEND_EVENTS.startPlayback, { id: snippet.id, dry: true });
  };

  const handleReveal = () => {
    emit(FRONTEND_EVENTS.revealSnippet, { id: snippet.id });
  };

  const handleDetectKey = () => {
    setDetecting(true);
    emit(FRONTEND_EVENTS.detectSnippetKey, { id: snippet.id });
  };

  const handleAnalyzeMelody = () => {
    emit(FRONTEND_EVENTS.analyzeSnippetMelody, { id: snippet.id });
  };

  const handlePlayMelody = () => {
    emit(FRONTEND_EVENTS.setSnippetMelodyPlayback, {
      id: snippet.id,
      enabled: !isMelodyPlaying,
    });
  };

  const auditionMelodyFrom = (startSample) => {
    emit(FRONTEND_EVENTS.setSnippetMelodyPlayback, {
      id: snippet.id,
      enabled: true,
      startSample,
    });
  };

  const toggleExpanded = () => setExpanded((v) => !v);

  const duration = Number(snippet.durationSeconds) || 0;
  const showPosition = isPlaying ? Math.min(duration, playPositionSeconds) : 0;
  const displayName = name.trim() || "Untitled snippet";
  const positionLabel = isPlaying
    ? `${formatTime(showPosition)} / ${formatTime(duration)}`
    : formatTime(duration);
  const hasKey = typeof snippet.key === "string" && snippet.key.length > 0;
  const hasNotes = Array.isArray(snippet.notes) && snippet.notes.length > 0;
  const hasAnalysis = hasKey || hasNotes;
  const melodyNotes = Array.isArray(snippet.melody) ? snippet.melody : [];
  const hasMelody = melodyNotes.length > 0;
  const melodyAnalysing = Boolean(snippet.melodyAnalysing);
  const keyConfidence = Number(snippet.keyConfidence) || 0;
  const keyTitle = hasKey
    ? `Detected key: ${snippet.key} (confidence ${Math.round(keyConfidence * 100)}%)`
    : "No key detected yet";
  const currentColor = snippetColor(color);
  const currentColorName = (() => {
    const custom = tagNames?.[color];
    if (typeof custom === "string" && custom.trim()) return custom.trim();
    return currentColor?.label ?? "";
  })();

  return (
    <article
      className={`snippet ${isPlaying ? "is-playing" : ""} ${expanded ? "is-expanded" : "is-mini"} ${selected ? "is-selected" : ""}`}
    >
      <header className="snippet-header">
        {selectable ? (
          <input
            type="checkbox"
            className="snippet-select-check"
            checked={selected}
            onChange={() => onToggleSelect?.()}
            onClick={(e) => e.stopPropagation()}
            aria-label={`Select ${displayName}`}
          />
        ) : null}
        <button
          type="button"
          className={`play-button ${isPlaying ? "is-playing" : ""}`}
          onClick={handlePlay}
          title={isPlaying ? "Stop playback" : "Play snippet"}
          aria-label={isPlaying ? "Stop playback" : "Play snippet"}
        >
          {isPlaying ? <IconStop size={13} /> : <IconPlay size={14} />}
        </button>
        <button
          type="button"
          className={`snippet-fav ${snippet.favourite ? "is-on" : ""}`}
          onClick={handleFavourite}
          title={snippet.favourite ? "Remove from favourites" : "Add to favourites"}
          aria-label={snippet.favourite ? "Remove from favourites" : "Add to favourites"}
          aria-pressed={Boolean(snippet.favourite)}
        >
          {snippet.favourite ? "★" : "☆"}
        </button>
        <div
          className="snippet-summary"
          role="button"
          tabIndex={0}
          aria-expanded={expanded}
          onClick={toggleExpanded}
          onKeyDown={(e) => {
            if (e.key === "Enter" || e.key === " ") {
              e.preventDefault();
              toggleExpanded();
            }
          }}
        >
          <span className="snippet-title-line">
            {currentColor ? (
              <span
                className="snippet-color-dot"
                style={{ background: currentColor.main }}
                title={currentColorName ? `Tag: ${currentColorName}` : `Colour: ${currentColor.label}`}
                aria-hidden="true"
              />
            ) : null}
            <span className="snippet-name" title={displayName}>{displayName}</span>
          </span>
          {hasKey ? (
            <span
              className="chip chip-key"
              title={keyTitle}
              aria-label={keyTitle}
            >
              {snippet.key}
            </span>
          ) : null}
          {snippet.hasDry ? (
            <span
              className="chip chip-di"
              title="Clean 24-bit dry (DI) companion saved"
            >
              DI
            </span>
          ) : null}
          {hasNotes ? (
            <span
              className="chip chip-notes"
              title={`Detected pitch classes: ${snippet.notes.join(", ")}`}
              aria-label={`Detected notes: ${snippet.notes.join(", ")}`}
            >
              {snippet.notes.join(" ")}
            </span>
          ) : null}
          <span className="snippet-duration">{positionLabel}</span>
          <span className="snippet-date">{formatDate(snippet.createdAt)}</span>
        </div>
        <button
          type="button"
          className="icon-btn snippet-expand-button"
          onClick={toggleExpanded}
          aria-expanded={expanded}
          aria-label={expanded ? "Collapse snippet" : "Expand snippet"}
          title={expanded ? "Collapse" : "Expand"}
        >
          {expanded ? <IconChevronUp size={14} /> : <IconChevronDown size={14} />}
        </button>
      </header>

      {expanded ? (
        <div className="snippet-details">
          <div
            ref={waveformRef}
            className={`snippet-waveform ${duration > 0 ? "is-seekable" : ""}`}
            role="slider"
            tabIndex={duration > 0 ? 0 : -1}
            aria-label="Playback position"
            aria-valuemin={0}
            aria-valuemax={Math.round(duration * 10) / 10}
            aria-valuenow={Math.round(showPosition * 10) / 10}
            aria-valuetext={`${formatTime(showPosition)} of ${formatTime(duration)}`}
            title={duration > 0 ? "Click or drag to play from a point" : undefined}
            onPointerDown={handleWavePointerDown}
            onPointerMove={handleWavePointerMove}
            onPointerUp={handleWavePointerUp}
            onPointerCancel={handleWavePointerUp}
            onKeyDown={handleWaveKeyDown}
            data-has-color={currentColor ? "true" : undefined}
            style={
              currentColor
                ? { "--snippet-tint": currentColor.soft, "--snippet-accent": currentColor.main }
                : undefined
            }
          >
            <Waveform peaks={snippet.peaks ?? []} width={520} height={56} />
            {isPlaying ? (
              <div
                className="snippet-playhead"
                style={{
                  left: duration > 0
                    ? `calc(6px + (100% - 12px) * ${Math.min(1, Math.max(0, playPositionSeconds / duration))})`
                    : "6px",
                }}
              />
            ) : null}
          </div>

          <div className="snippet-field snippet-color-field">
            <span>Colour</span>
            <div className="snippet-swatches" role="group" aria-label="Snippet colour">
              {SNIPPET_COLORS.map((c) => (
                <button
                  key={c.key}
                  type="button"
                  className={`snippet-swatch ${color === c.key ? "is-active" : ""}`}
                  style={{ background: c.main }}
                  onClick={() => handleColor(c.key)}
                  title={`${c.label} colour`}
                  aria-label={`${c.label} colour`}
                  aria-pressed={color === c.key}
                />
              ))}
              <button
                type="button"
                className={`snippet-swatch snippet-swatch-none ${!color ? "is-active" : ""}`}
                onClick={() => handleColor("")}
                title="No colour"
                aria-label="No colour"
                aria-pressed={!color}
              >
                <IconX size={10} />
              </button>
            </div>
          </div>

          {setlists.length > 0 || reorderContext ? (
            <div className="snippet-field snippet-setlist-field">
              <span>Setlists</span>
              <div className="snippet-setlist-chips" role="group" aria-label="Setlists">
                {setlists.map((sl) => {
                  const member = Array.isArray(sl.ids) && sl.ids.includes(snippet.id);
                  return (
                    <button
                      key={sl.id}
                      type="button"
                      className={`snippet-setlist-chip ${member ? "is-active" : ""}`}
                      aria-pressed={member}
                      onClick={() => onToggleSnippetSetlist?.(sl.id, snippet.id, !member)}
                      title={member ? `Remove from ${sl.name}` : `Add to ${sl.name}`}
                    >
                      {member ? "✓ " : "+ "}
                      {sl.name}
                    </button>
                  );
                })}
                {reorderContext ? (
                  <span className="snippet-setlist-reorder" role="group" aria-label="Reorder in this setlist">
                    <button
                      type="button"
                      className="snippet-setlist-move"
                      disabled={reorderContext.index <= 0}
                      onClick={() => reorderContext.onMove(-1)}
                      aria-label="Move earlier in setlist"
                      title="Move earlier in this setlist"
                    >
                      ↑
                    </button>
                    <span className="snippet-setlist-position">{reorderContext.index + 1}/{reorderContext.count}</span>
                    <button
                      type="button"
                      className="snippet-setlist-move"
                      disabled={reorderContext.index >= reorderContext.count - 1}
                      onClick={() => reorderContext.onMove(1)}
                      aria-label="Move later in setlist"
                      title="Move later in this setlist"
                    >
                      ↓
                    </button>
                  </span>
                ) : null}
              </div>
            </div>
          ) : null}

          <label className="snippet-field">
            <span>Name</span>
            <input
              type="text"
              value={name}
              maxLength={80}
              onChange={(e) => setName(e.target.value)}
              onBlur={commitMeta}
              onKeyDown={(e) => { if (e.key === "Enter") e.currentTarget.blur(); }}
              placeholder="Untitled snippet"
            />
          </label>

          <label className="snippet-field">
            <span>Comments</span>
            <textarea
              rows={3}
              value={comments}
              maxLength={2000}
              onChange={(e) => setComments(e.target.value)}
              onBlur={commitMeta}
              placeholder="What did you play? Tuning, take notes, what to work on…"
            />
          </label>

          <div className="snippet-field snippet-gain-field">
            <span>Gain</span>
            <div className="snippet-gain-controls">
              <Knob
                label="Gain"
                min={-24}
                max={24}
                value={gainDb}
                onChange={handleGain}
                step="0.5"
                decimals={1}
                unit="dB"
                className="snippet-gain-knob"
                title="Non-destructive playback trim for this snippet — never baked into the WAV"
              />
              <button
                type="button"
                className="btn btn-sm"
                onClick={handleNormalize}
                title="Set the trim so this snippet's peak lands at -1 dBFS"
              >
                Normalize
              </button>
            </div>
          </div>

          <div className="snippet-field snippet-melody-field">
            <span>Melody</span>
            <div className="snippet-melody">
              <div className="snippet-melody-head">
                {hasKey ? (
                  <span className="snippet-melody-key" title={keyTitle}>Key {snippet.key}</span>
                ) : null}
                {melodyAnalysing ? <span className="melody-spinner" aria-hidden="true" /> : null}
                <span className="snippet-melody-status" role="status" aria-live="polite">
                  {melodyAnalysing
                    ? "Analysing melody…"
                    : hasMelody
                      ? `${melodyNotes.length} note${melodyNotes.length === 1 ? "" : "s"} found — click a note to hear it`
                      : "No melody analysed yet — extract the pitches to see and hear the line"}
                </span>
              </div>
              <PianoRoll
                notes={melodyNotes}
                totalSamples={Number(snippet.numSamples) || 0}
                sampleRate={Number(snippet.sampleRate) || 0}
                keySignature={snippet.key ?? ""}
                onAudition={auditionMelodyFrom}
                height={72}
              />
              <div className="snippet-melody-actions">
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={handleAnalyzeMelody}
                  disabled={melodyAnalysing}
                  title="Extract the melody (monophonic pitches) from this snippet"
                >
                  <IconAnalyze size={13} />
                  {melodyAnalysing ? "Analysing…" : hasMelody ? "Re-analyse melody" : "Analyse melody"}
                </button>
                <button
                  type="button"
                  className="btn btn-sm"
                  onClick={handlePlayMelody}
                  disabled={!hasMelody}
                  title="Play the extracted melody with the built-in synth (monitor only)"
                >
                  {isMelodyPlaying ? <IconStop size={13} /> : <IconPlay size={13} />}
                  {isMelodyPlaying ? "Stop melody" : "Play melody"}
                </button>
              </div>
            </div>
          </div>

          <footer className="snippet-footer">
            <div className="snippet-meta">
              #{snippet.id} · {Number(snippet.numChannels) || 0}ch · {Math.round(Number(snippet.sampleRate) || 0)} Hz
              {hasKey
                ? <span className="snippet-key-inline" title={keyTitle}>
                    {" "}· key <strong>{snippet.key}</strong> ({Math.round(keyConfidence * 100)}%)
                  </span>
                : <span className="snippet-key-inline snippet-key-empty"> · no key detected</span>}
              {hasNotes
                ? <span
                    className="snippet-notes-inline"
                    title={`Detected pitch classes: ${snippet.notes.join(", ")}`}
                  > · notes <strong>{snippet.notes.join(" ")}</strong></span>
                : null}
              {Number(snippet.melodyCount) > 0
                ? <span
                    className="snippet-melody-inline"
                    title="Notes extracted from the take's melody"
                  > · melody <strong>{Number(snippet.melodyCount)}</strong></span>
                : null}
              {snippet.savedPath ? <span className="snippet-saved"> · saved</span> : null}
            </div>
            <div className="snippet-actions">
              <button
                type="button"
                className="btn btn-sm"
                onClick={handleDetectKey}
                disabled={detecting}
                title={
                  hasAnalysis
                    ? "Re-analyse the snippet (key + detected notes)"
                    : "Analyse the snippet to detect the key and notes"
                }
              >
                <IconAnalyze size={13} />
                {detecting ? "Analysing…" : hasAnalysis ? "Re-analyse" : "Analyse"}
              </button>
              <button
                type="button"
                className="btn btn-sm"
                onClick={handleSave}
                title="Save snippet to a WAV file"
              >
                <IconSave size={13} />
                Save
              </button>
              <button
                type="button"
                className={`btn btn-sm ${confirmLoad ? "is-armed" : ""}`}
                onClick={handleLoadIntoLooper}
                title={loopHasLoop
                  ? (confirmLoad
                      ? "Click again to replace the current loop"
                      : "Load this snippet into the looper, replacing the current loop")
                  : "Load this snippet into the looper to play over it"}
              >
                {confirmLoad ? "Replace loop?" : "Load into looper"}
              </button>
              <button
                type="button"
                className="btn btn-sm"
                onClick={handleExport}
                title="Export as WAV, AIFF or FLAC — the Gain trim is baked into the exported file"
              >
                <IconArrowDown size={13} />
                Export
              </button>
              {snippet.hasDry ? (
                <>
                  <button
                    type="button"
                    className={`btn btn-sm ${isPlaying && isPlayingDry ? "is-active" : ""}`}
                    onClick={handlePlayDry}
                    title="Audition the clean dry (DI) companion recording"
                  >
                    {isPlaying && isPlayingDry ? <IconStop size={13} /> : <IconPlay size={13} />}
                    {isPlaying && isPlayingDry ? "Stop DI" : "Play DI"}
                  </button>
                  <button
                    type="button"
                    className="btn btn-sm"
                    onClick={handleExportDry}
                    title="Export the clean 24-bit dry (DI) companion file"
                  >
                    <IconArrowDown size={13} />
                    Export DI
                  </button>
                </>
              ) : null}
              <button
                type="button"
                className="btn btn-sm"
                onClick={handleReveal}
                disabled={!snippet.savedPath}
                title="Reveal saved file in Explorer"
              >
                <IconExternal size={13} />
                Reveal
              </button>
              <button
                type="button"
                className={`btn btn-sm btn-danger ${confirmDelete ? "is-armed" : ""}`}
                onClick={handleDelete}
                title={confirmDelete
                  ? "Click again to permanently delete this snippet"
                  : "Delete snippet"}
              >
                <IconTrash size={13} />
                {confirmDelete ? "Confirm?" : "Delete"}
              </button>
            </div>
          </footer>
        </div>
      ) : null}
    </article>
  );
}
