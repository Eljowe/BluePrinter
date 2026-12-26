import { useEffect, useMemo, useRef, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { SNIPPET_COLORS, formatDate, snippetColor } from "../utils";
import { IconSearch, IconX } from "./icons";

// Colour-tag swatch selector shared by the save form and the inline card
// editor. The trailing dashed button clears the colour ("").
function JamSetColorSwatches({ value, onChange, label }) {
  return (
    <div className="jam-sets-swatches" role="group" aria-label={label}>
      {SNIPPET_COLORS.map((c) => (
        <button
          key={c.key}
          type="button"
          className={`jam-sets-swatch ${value === c.key ? "is-active" : ""}`}
          style={{ background: c.main }}
          onClick={() => onChange(c.key)}
          title={`${c.label} colour`}
          aria-label={`${c.label} colour`}
          aria-pressed={value === c.key}
        />
      ))}
      <button
        type="button"
        className={`jam-sets-swatch jam-sets-swatch-none ${!value ? "is-active" : ""}`}
        onClick={() => onChange("")}
        title="No colour — clear colour tag"
        aria-label="No colour"
        aria-pressed={!value}
      >
        <IconX size={10} />
      </button>
    </div>
  );
}

export function JamSetsDrawer({
  sets = [],
  activeSetId = "",
  activeSetName = "",
  activeSetKey = "",
  activeSetColor = "",
  activeSetTags = "",
  activeSetComments = "",
  activeSetFavourite = false,
  bpm,
  currentKeyLabel = "",
  pianoRollKeyLabel = "",
}) {
  const rollKeyLabel = currentKeyLabel || pianoRollKeyLabel;

  // Save-form drafts. When a set is active they start from that set's
  // metadata so "Update Set" preserves it; the Key falls back to the
  // current Piano Roll key/scale label for a fresh set.
  const [draftName, setDraftName] = useState(activeSetName || "");
  const [draftKey, setDraftKey] = useState(activeSetKey || rollKeyLabel || "");
  const [draftTags, setDraftTags] = useState(activeSetTags || "");
  const [draftComments, setDraftComments] = useState(activeSetComments || "");
  const [draftColor, setDraftColor] = useState(activeSetColor || "");
  const [draftFavourite, setDraftFavourite] = useState(Boolean(activeSetFavourite));

  const [searchQuery, setSearchQuery] = useState("");
  const [favouritesOnly, setFavouritesOnly] = useState(false);
  const [colorFilter, setColorFilter] = useState("");

  const [editingId, setEditingId] = useState("");
  const [editName, setEditName] = useState("");
  const [editKey, setEditKey] = useState("");
  const [editColor, setEditColor] = useState("");
  const [editTags, setEditTags] = useState("");
  const [editComments, setEditComments] = useState("");

  const [confirmDeleteSetId, setConfirmDeleteSetId] = useState("");

  // Sync the save-form drafts when the active set changes (e.g. the user
  // loads a set): populate the form with that set's metadata so updating
  // it preserves name/key/tags/comments/colour/favourite. The ref guard
  // keeps later echoes of the same active set (or a manual Piano Roll key
  // change) from clobbering in-progress edits.
  const syncedSetIdRef = useRef(activeSetId);
  useEffect(() => {
    if (syncedSetIdRef.current === activeSetId) return;
    syncedSetIdRef.current = activeSetId;
    setDraftName(activeSetName || "");
    setDraftKey(activeSetKey || rollKeyLabel || "");
    setDraftTags(activeSetTags || "");
    setDraftComments(activeSetComments || "");
    setDraftColor(activeSetColor || "");
    setDraftFavourite(Boolean(activeSetFavourite));
    setEditingId("");
    setConfirmDeleteSetId("");
  }, [activeSetId, activeSetName, activeSetKey, activeSetColor, activeSetTags, activeSetComments, activeSetFavourite, rollKeyLabel]);

  // Two-step delete arms auto-disarm after a few seconds (as on snippet cards).
  useEffect(() => {
    if (!confirmDeleteSetId) return undefined;
    const t = setTimeout(() => setConfirmDeleteSetId(""), 3500);
    return () => clearTimeout(t);
  }, [confirmDeleteSetId]);

  const filteredSets = useMemo(() => {
    const query = searchQuery.trim().toLowerCase();
    return sets.filter((s) => {
      if (favouritesOnly && !s.favourite) return false;
      if (colorFilter && s.color !== colorFilter) return false;
      if (!query) return true;
      return [s.name, s.key, s.tags, s.comments].some((value) =>
        String(value ?? "").toLowerCase().includes(query));
    });
  }, [sets, searchQuery, favouritesOnly, colorFilter]);

  const hasActiveFilters = Boolean(searchQuery.trim() || favouritesOnly || colorFilter);
  const clearFilters = () => {
    setSearchQuery("");
    setFavouritesOnly(false);
    setColorFilter("");
  };

  const toggleFavourite = (s) => {
    emit(FRONTEND_EVENTS.jamUpdateSetMeta, {
      id: s.id,
      name: s.name ?? "",
      key: s.key ?? "",
      color: s.color ?? "",
      tags: s.tags ?? "",
      comments: s.comments ?? "",
      favourite: !s.favourite,
    });
  };

  const toggleEdit = (s) => {
    if (editingId === s.id) {
      setEditingId("");
      return;
    }
    setEditingId(s.id);
    setEditName(s.name ?? "");
    setEditKey(s.key ?? "");
    setEditColor(s.color ?? "");
    setEditTags(s.tags ?? "");
    setEditComments(s.comments ?? "");
  };

  const saveEdit = (s) => {
    emit(FRONTEND_EVENTS.jamUpdateSetMeta, {
      id: s.id,
      name: editName.trim() || s.name,
      key: editKey.trim(),
      color: editColor,
      tags: editTags.trim(),
      comments: editComments,
      favourite: Boolean(s.favourite),
    });
    setEditingId("");
  };

  const bpmValue = Number(bpm);

  return (
    <section className="stage-band jam-sets-band" aria-label="Jam Sets">
      <div className="bp-section-head stage-band-head">
        <span className="section-index" aria-hidden="true">00</span>
        <h2 className="bp-section-title">Jam Sets</h2>
        {sets.length > 0 ? (
          <span className="stage-rig-meta">
            {sets.length} saved{activeSetName ? ` · ${activeSetName}` : ""}
          </span>
        ) : null}
      </div>

      {/* Save / metadata form */}
      <div className="jam-sets-save-form">
        <label className="jam-sets-field jam-sets-field-name">
          <span>Name</span>
          <input
            type="text"
            value={draftName}
            maxLength={64}
            onChange={(e) => setDraftName(e.target.value)}
            placeholder={activeSetName ? `Set name (default: ${activeSetName})` : "New Jam Set name…"}
          />
        </label>
        <label className="jam-sets-field">
          <span>Key</span>
          <input
            type="text"
            value={draftKey}
            maxLength={32}
            onChange={(e) => setDraftKey(e.target.value)}
            placeholder={rollKeyLabel ? `e.g. ${rollKeyLabel}` : "e.g. A minor"}
          />
        </label>
        <label className="jam-sets-field">
          <span>Tags</span>
          <input
            type="text"
            value={draftTags}
            maxLength={256}
            onChange={(e) => setDraftTags(e.target.value)}
            placeholder="acid, live, drop-d"
          />
        </label>
        <div className="jam-sets-field">
          <span>Colour</span>
          <JamSetColorSwatches value={draftColor} onChange={setDraftColor} label="Jam Set colour" />
        </div>
        <label className="jam-sets-field jam-sets-field-comments">
          <span>Comments</span>
          <textarea
            rows={2}
            value={draftComments}
            maxLength={2000}
            onChange={(e) => setDraftComments(e.target.value)}
            placeholder="Notes, tuning, gear recall…"
          />
        </label>
        <div className="jam-sets-save-row">
          <button
            type="button"
            className={`jam-sets-fav-toggle ${draftFavourite ? "is-on" : ""}`}
            onClick={() => setDraftFavourite((v) => !v)}
            aria-pressed={draftFavourite}
            title={draftFavourite ? "Remove from favourites" : "Add to favourites"}
          >
            {draftFavourite ? "★ Favourite" : "☆ Favourite"}
          </button>
          {activeSetId ? (
            <>
              <button
                type="button"
                className="btn btn-primary btn-sm"
                onClick={() => emit(FRONTEND_EVENTS.jamSaveSet, {
                  id: activeSetId,
                  name: draftName.trim() || activeSetName || "Jam Set",
                  key: draftKey.trim(),
                  color: draftColor,
                  tags: draftTags.trim(),
                  comments: draftComments,
                  favourite: draftFavourite,
                })}
                title="Save the current Jam state over the active set, keeping its metadata"
              >
                Update Set
              </button>
              <button
                type="button"
                className="btn btn-sm"
                onClick={() => emit(FRONTEND_EVENTS.jamSaveSet, {
                  id: "",
                  name: draftName.trim() || activeSetName || "Jam Set",
                  key: draftKey.trim(),
                  color: draftColor,
                  tags: draftTags.trim(),
                  comments: draftComments,
                  favourite: draftFavourite,
                })}
                title="Save the current Jam state as a new set — the active set is not overwritten"
              >
                Save as New
              </button>
            </>
          ) : (
            <button
              type="button"
              className="btn btn-primary btn-sm"
              onClick={() => emit(FRONTEND_EVENTS.jamSaveSet, {
                id: "",
                name: draftName.trim() || activeSetName || "Jam Set",
                key: draftKey.trim(),
                color: draftColor,
                tags: draftTags.trim(),
                comments: draftComments,
                favourite: draftFavourite,
              })}
              title="Save the current Jam state as a new set"
            >
              Save Set
            </button>
          )}
          {Number.isFinite(bpmValue) && bpmValue > 0 ? (
            <span className="jam-sets-bpm" title="Tempo saved with the set">{Math.round(bpmValue)} BPM</span>
          ) : null}
        </div>
      </div>

      {/* Filter & search bar */}
      {sets.length > 0 ? (
        <div className="jam-sets-filter-bar" role="search">
          <label className="jam-sets-search">
            <IconSearch size={13} />
            <input
              type="text"
              value={searchQuery}
              onChange={(e) => setSearchQuery(e.target.value)}
              placeholder="Search name, key, tags, comments…"
              aria-label="Search Jam Sets"
            />
          </label>
          <button
            type="button"
            className={`jam-sets-fav-filter ${favouritesOnly ? "is-active" : ""}`}
            onClick={() => setFavouritesOnly((v) => !v)}
            aria-pressed={favouritesOnly}
            title="Show favourites only"
          >
            ★ Favourites
          </button>
          <div className="jam-sets-color-filter" role="group" aria-label="Filter by colour">
            {SNIPPET_COLORS.map((c) => (
              <button
                key={c.key}
                type="button"
                className={`jam-sets-swatch jam-sets-color-filter-swatch ${colorFilter === c.key ? "is-active" : ""}`}
                style={{ background: c.main }}
                onClick={() => setColorFilter(colorFilter === c.key ? "" : c.key)}
                title={`Filter by ${c.label} colour`}
                aria-label={`Filter by ${c.label} colour`}
                aria-pressed={colorFilter === c.key}
              />
            ))}
          </div>
          {hasActiveFilters ? (
            <button type="button" className="stage-mini-btn" onClick={clearFilters}>
              Clear
            </button>
          ) : null}
          <span className="jam-sets-filter-count" role="status">
            {hasActiveFilters ? `${filteredSets.length} / ${sets.length}` : sets.length}
          </span>
        </div>
      ) : null}

      {/* Saved Jam Set cards */}
      {sets.length === 0 ? (
        <p className="stage-empty-hint jam-sets-empty">No saved Jam Sets yet.</p>
      ) : filteredSets.length === 0 ? (
        <p className="stage-empty-hint jam-sets-empty">
          No Jam Sets match the current filters.{" "}
          <button type="button" className="stage-mini-btn" onClick={clearFilters}>
            Clear filters
          </button>
        </p>
      ) : (
        <div className="jam-sets-list">
          {filteredSets.map((s) => {
            const colorMeta = snippetColor(s.color);
            const tags = s.tags
              ? String(s.tags).split(",").map((t) => t.trim()).filter(Boolean)
              : [];
            const isActive = s.id === activeSetId;
            const isEditing = editingId === s.id;
            const dateLabel = formatDate(s.updatedAt);
            const commentsLabel = String(s.comments ?? "").trim();

            return (
              <article
                key={s.id}
                className={`jam-sets-card ${isActive ? "is-active" : ""}`}
                style={colorMeta ? { "--jam-set-accent": colorMeta.main } : undefined}
              >
                <div className="jam-sets-card-main">
                  <button
                    type="button"
                    className={`jam-sets-card-fav ${s.favourite ? "is-on" : ""}`}
                    onClick={() => toggleFavourite(s)}
                    title={s.favourite ? "Remove from favourites" : "Add to favourites"}
                    aria-label={s.favourite ? `Remove ${s.name} from favourites` : `Add ${s.name} to favourites`}
                    aria-pressed={Boolean(s.favourite)}
                  >
                    {s.favourite ? "★" : "☆"}
                  </button>
                  <div className="jam-sets-card-body">
                    <div className="jam-sets-card-title-row">
                      {colorMeta ? (
                        <span
                          className="jam-sets-color-dot"
                          style={{ background: colorMeta.main }}
                          title={`Colour: ${colorMeta.label}`}
                          aria-hidden="true"
                        />
                      ) : null}
                      <strong className="jam-sets-card-name" title={s.name}>{s.name}</strong>
                      <span className="jam-sets-badge">{Math.round(Number(s.bpm) || 0)} BPM</span>
                      {s.key ? <span className="jam-sets-badge jam-sets-badge-key">{s.key}</span> : null}
                      {isActive ? <span className="jam-sets-badge jam-sets-badge-active">Active</span> : null}
                      {dateLabel ? <span className="jam-sets-date">{dateLabel}</span> : null}
                    </div>
                    {tags.length > 0 ? (
                      <div className="jam-sets-tags">
                        {tags.map((tag, idx) => (
                          <span key={`${tag}-${idx}`} className="jam-sets-tag-pill">{tag}</span>
                        ))}
                      </div>
                    ) : null}
                    {commentsLabel ? (
                      <p className="jam-sets-comments" title={s.comments}>{s.comments}</p>
                    ) : null}
                  </div>
                  <span className="jam-sets-card-actions">
                    <button
                      type="button"
                      className="stage-mini-btn"
                      onClick={() => emit(FRONTEND_EVENTS.jamLoadSet, { id: s.id })}
                      title="Load this set into Jam Mode"
                    >
                      Load
                    </button>
                    <button
                      type="button"
                      className={`stage-mini-btn ${isEditing ? "is-learning" : ""}`}
                      onClick={() => toggleEdit(s)}
                      aria-expanded={isEditing}
                      title="Edit name, key, colour, tags and comments"
                    >
                      Edit
                    </button>
                    {confirmDeleteSetId === s.id ? (
                      <button
                        type="button"
                        className="stage-mini-btn is-danger is-confirm"
                        onClick={() => {
                          setConfirmDeleteSetId("");
                          if (editingId === s.id) setEditingId("");
                          emit(FRONTEND_EVENTS.jamDeleteSet, { id: s.id });
                        }}
                        title="Click again to permanently delete this Jam Set"
                      >
                        Confirm?
                      </button>
                    ) : (
                      <button
                        type="button"
                        className="stage-mini-btn is-danger"
                        onClick={() => setConfirmDeleteSetId(s.id)}
                        title="Delete this Jam Set"
                      >
                        Delete
                      </button>
                    )}
                  </span>
                </div>

                {isEditing ? (
                  <div className="jam-sets-edit-form">
                    <label className="jam-sets-field jam-sets-field-name">
                      <span>Name</span>
                      <input
                        type="text"
                        value={editName}
                        maxLength={64}
                        onChange={(e) => setEditName(e.target.value)}
                        placeholder="Jam Set name"
                      />
                    </label>
                    <label className="jam-sets-field">
                      <span>Key</span>
                      <input
                        type="text"
                        value={editKey}
                        maxLength={32}
                        onChange={(e) => setEditKey(e.target.value)}
                        placeholder="e.g. A minor"
                      />
                    </label>
                    <div className="jam-sets-field">
                      <span>Colour</span>
                      <JamSetColorSwatches value={editColor} onChange={setEditColor} label={`Colour for ${s.name}`} />
                    </div>
                    <label className="jam-sets-field">
                      <span>Tags</span>
                      <input
                        type="text"
                        value={editTags}
                        maxLength={256}
                        onChange={(e) => setEditTags(e.target.value)}
                        placeholder="acid, live, drop-d"
                      />
                    </label>
                    <label className="jam-sets-field jam-sets-field-comments">
                      <span>Comments</span>
                      <textarea
                        rows={2}
                        value={editComments}
                        maxLength={2000}
                        onChange={(e) => setEditComments(e.target.value)}
                        placeholder="Notes, tuning, gear recall…"
                      />
                    </label>
                    <div className="jam-sets-edit-actions">
                      <button
                        type="button"
                        className="btn btn-primary btn-sm"
                        onClick={() => saveEdit(s)}
                      >
                        Save
                      </button>
                      <button
                        type="button"
                        className="btn btn-sm"
                        onClick={() => setEditingId("")}
                      >
                        Cancel
                      </button>
                    </div>
                  </div>
                ) : null}
              </article>
            );
          })}
        </div>
      )}
    </section>
  );
}
