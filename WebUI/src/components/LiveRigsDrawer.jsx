import { useEffect, useMemo, useRef, useState } from "react";
import { emit, FRONTEND_EVENTS } from "../bridge";
import { SNIPPET_COLORS, formatDate, snippetColor } from "../utils";
import { IconSearch, IconX } from "./icons";

// Colour-tag swatch selector shared by the save form and the inline card
// editor. The trailing dashed button clears the colour ("").
// Reuses the Jam Sets drawer classes (.jam-sets-*) so no duplicate CSS
// is needed — the Live Rigs drawer is a visual sibling of Jam Sets.
function LiveRigColorSwatches({ value, onChange, label }) {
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

export function LiveRigsDrawer({
  rigs = [],
  activeRigId = "",
  activeRigName = "",
  activeRigColor = "",
  activeRigTags = "",
  activeRigComments = "",
  activeRigFavourite = false,
  headerAction = null,
}) {
  // Save-form drafts. When a rig is active they start from that rig's
  // metadata so "Update Rig" preserves it.
  const [draftName, setDraftName] = useState(activeRigName || "");
  const [draftTags, setDraftTags] = useState(activeRigTags || "");
  const [draftComments, setDraftComments] = useState(activeRigComments || "");
  const [draftColor, setDraftColor] = useState(activeRigColor || "");
  const [draftFavourite, setDraftFavourite] = useState(Boolean(activeRigFavourite));

  const [searchQuery, setSearchQuery] = useState("");
  const [favouritesOnly, setFavouritesOnly] = useState(false);
  const [colorFilter, setColorFilter] = useState("");

  const [editingId, setEditingId] = useState("");
  const [editName, setEditName] = useState("");
  const [editColor, setEditColor] = useState("");
  const [editTags, setEditTags] = useState("");
  const [editComments, setEditComments] = useState("");

  const [confirmDeleteRigId, setConfirmDeleteRigId] = useState("");

  // Sync the save-form drafts when the active rig changes (e.g. the user
  // loads a rig): populate the form with that rig's metadata so updating
  // it preserves name/tags/comments/colour/favourite. The ref guard
  // keeps later echoes of the same active rig from clobbering
  // in-progress edits.
  const syncedRigIdRef = useRef(activeRigId);
  useEffect(() => {
    if (syncedRigIdRef.current === activeRigId) return;
    syncedRigIdRef.current = activeRigId;
    setDraftName(activeRigName || "");
    setDraftTags(activeRigTags || "");
    setDraftComments(activeRigComments || "");
    setDraftColor(activeRigColor || "");
    setDraftFavourite(Boolean(activeRigFavourite));
    setEditingId("");
    setConfirmDeleteRigId("");
  }, [activeRigId, activeRigName, activeRigColor, activeRigTags, activeRigComments, activeRigFavourite]);

  // Two-step delete arms auto-disarm after a few seconds (as on Jam Sets).
  useEffect(() => {
    if (!confirmDeleteRigId) return undefined;
    const t = setTimeout(() => setConfirmDeleteRigId(""), 3500);
    return () => clearTimeout(t);
  }, [confirmDeleteRigId]);

  const filteredRigs = useMemo(() => {
    const query = searchQuery.trim().toLowerCase();
    return rigs.filter((r) => {
      if (favouritesOnly && !r.favourite) return false;
      if (colorFilter && r.color !== colorFilter) return false;
      if (!query) return true;
      return [r.name, r.tags, r.comments].some((value) =>
        String(value ?? "").toLowerCase().includes(query));
    });
  }, [rigs, searchQuery, favouritesOnly, colorFilter]);

  const hasActiveFilters = Boolean(searchQuery.trim() || favouritesOnly || colorFilter);
  const clearFilters = () => {
    setSearchQuery("");
    setFavouritesOnly(false);
    setColorFilter("");
  };

  const toggleFavourite = (r) => {
    emit(FRONTEND_EVENTS.liveUpdateRigMeta, {
      id: r.id,
      name: r.name ?? "",
      color: r.color ?? "",
      tags: r.tags ?? "",
      comments: r.comments ?? "",
      favourite: !r.favourite,
    });
  };

  const toggleEdit = (r) => {
    if (editingId === r.id) {
      setEditingId("");
      return;
    }
    setEditingId(r.id);
    setEditName(r.name ?? "");
    setEditColor(r.color ?? "");
    setEditTags(r.tags ?? "");
    setEditComments(r.comments ?? "");
  };

  const saveEdit = (r) => {
    emit(FRONTEND_EVENTS.liveUpdateRigMeta, {
      id: r.id,
      name: editName.trim() || r.name,
      color: editColor,
      tags: editTags.trim(),
      comments: editComments,
      favourite: Boolean(r.favourite),
    });
    setEditingId("");
  };

  const savePayload = (id) => ({
    id,
    name: draftName.trim() || activeRigName || "Live Rig",
    color: draftColor,
    tags: draftTags.trim(),
    comments: draftComments,
    favourite: draftFavourite,
  });

  return (
    <section className="stage-band jam-sets-band" aria-label="Saved Live Rigs">
      <div className="bp-section-head stage-band-head">
        <span className="section-index" aria-hidden="true">04</span>
        <h2 className="bp-section-title">Live Rigs</h2>
        {rigs.length > 0 ? (
          <span className="stage-rig-meta">
            {rigs.length} saved{activeRigName ? ` · ${activeRigName}` : ""}
          </span>
        ) : null}
        {headerAction}
      </div>

      {/* Save / metadata form */}
      <div className="jam-sets-save-form">
        <label className="jam-sets-field jam-sets-field-name">
          <span>Name</span>
          <input
            type="text"
            value={draftName}
            maxLength={80}
            onChange={(e) => setDraftName(e.target.value)}
            placeholder={activeRigName ? `Rig name (default: ${activeRigName})` : "New Live Rig name…"}
          />
        </label>
        <label className="jam-sets-field">
          <span>Tags</span>
          <input
            type="text"
            value={draftTags}
            maxLength={256}
            onChange={(e) => setDraftTags(e.target.value)}
            placeholder="live, acoustic, lead"
          />
        </label>
        <div className="jam-sets-field">
          <span>Colour</span>
          <LiveRigColorSwatches value={draftColor} onChange={setDraftColor} label="Live Rig colour" />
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
          {activeRigId ? (
            <>
              <button
                type="button"
                className="btn btn-primary btn-sm"
                onClick={() => emit(FRONTEND_EVENTS.liveSaveRig, savePayload(activeRigId))}
                title="Save the current chains, scenes and stompboxes over the active rig, keeping its metadata"
              >
                Update Rig
              </button>
              <button
                type="button"
                className="btn btn-sm"
                onClick={() => emit(FRONTEND_EVENTS.liveSaveRig, savePayload(""))}
                title="Save the current chains, scenes and stompboxes as a new rig — the active rig is not overwritten"
              >
                Save as New
              </button>
            </>
          ) : (
            <button
              type="button"
              className="btn btn-primary btn-sm"
              onClick={() => emit(FRONTEND_EVENTS.liveSaveRig, savePayload(""))}
              title="Save the current chains, scenes and stompboxes as a new rig"
            >
              Save Rig
            </button>
          )}
        </div>
      </div>

      {/* Filter & search bar */}
      {rigs.length > 0 ? (
        <div className="jam-sets-filter-bar" role="search">
          <label className="jam-sets-search">
            <IconSearch size={13} />
            <input
              type="text"
              value={searchQuery}
              onChange={(e) => setSearchQuery(e.target.value)}
              placeholder="Search name, tags, comments…"
              aria-label="Search Live Rigs"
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
            {hasActiveFilters ? `${filteredRigs.length} / ${rigs.length}` : rigs.length}
          </span>
        </div>
      ) : null}

      {/* Saved Live Rig cards */}
      {rigs.length === 0 ? (
        <p className="stage-empty-hint jam-sets-empty">
          No saved Rigs yet — save your current chains, scenes, and stompboxes above.
        </p>
      ) : filteredRigs.length === 0 ? (
        <p className="stage-empty-hint jam-sets-empty">
          No Live Rigs match the current filters.{" "}
          <button type="button" className="stage-mini-btn" onClick={clearFilters}>
            Clear filters
          </button>
        </p>
      ) : (
        <div className="jam-sets-list">
          {filteredRigs.map((r) => {
            const colorMeta = snippetColor(r.color);
            const tags = r.tags
              ? String(r.tags).split(",").map((t) => t.trim()).filter(Boolean)
              : [];
            const isActive = r.id === activeRigId;
            const isEditing = editingId === r.id;
            const dateLabel = formatDate(r.updatedAt);
            const commentsLabel = String(r.comments ?? "").trim();

            return (
              <article
                key={r.id}
                className={`jam-sets-card ${isActive ? "is-active" : ""}`}
                style={colorMeta ? { "--jam-set-accent": colorMeta.main } : undefined}
              >
                <div className="jam-sets-card-main">
                  <button
                    type="button"
                    className={`jam-sets-card-fav ${r.favourite ? "is-on" : ""}`}
                    onClick={() => toggleFavourite(r)}
                    title={r.favourite ? "Remove from favourites" : "Add to favourites"}
                    aria-label={r.favourite ? `Remove ${r.name} from favourites` : `Add ${r.name} to favourites`}
                    aria-pressed={Boolean(r.favourite)}
                  >
                    {r.favourite ? "★" : "☆"}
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
                      <strong className="jam-sets-card-name" title={r.name}>{r.name}</strong>
                      <span className="jam-sets-badge">{r.sceneCount} scenes</span>
                      <span className="jam-sets-badge jam-sets-badge-key">{r.stompboxCount} stomps</span>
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
                      <p className="jam-sets-comments" title={r.comments}>{r.comments}</p>
                    ) : null}
                  </div>
                  <span className="jam-sets-card-actions">
                    <button
                      type="button"
                      className="stage-mini-btn"
                      onClick={() => {
                        setConfirmDeleteRigId("");
                        emit(FRONTEND_EVENTS.liveLoadRig, { id: r.id });
                      }}
                      title="Load this rig into Stage Mode"
                    >
                      Load
                    </button>
                    <button
                      type="button"
                      className={`stage-mini-btn ${isEditing ? "is-learning" : ""}`}
                      onClick={() => toggleEdit(r)}
                      aria-expanded={isEditing}
                      title="Edit name, colour, tags and comments"
                    >
                      Edit
                    </button>
                    {confirmDeleteRigId === r.id ? (
                      <button
                        type="button"
                        className="stage-mini-btn is-danger is-confirm"
                        onClick={() => {
                          setConfirmDeleteRigId("");
                          if (editingId === r.id) setEditingId("");
                          emit(FRONTEND_EVENTS.liveDeleteRig, { id: r.id });
                        }}
                        title="Click again to permanently delete this Live Rig"
                      >
                        Confirm?
                      </button>
                    ) : (
                      <button
                        type="button"
                        className="stage-mini-btn is-danger"
                        onClick={() => setConfirmDeleteRigId(r.id)}
                        title="Delete this Live Rig"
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
                        maxLength={80}
                        onChange={(e) => setEditName(e.target.value)}
                        placeholder="Live Rig name"
                      />
                    </label>
                    <div className="jam-sets-field">
                      <span>Colour</span>
                      <LiveRigColorSwatches value={editColor} onChange={setEditColor} label={`Colour for ${r.name}`} />
                    </div>
                    <label className="jam-sets-field">
                      <span>Tags</span>
                      <input
                        type="text"
                        value={editTags}
                        maxLength={256}
                        onChange={(e) => setEditTags(e.target.value)}
                        placeholder="live, acoustic, lead"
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
                        onClick={() => saveEdit(r)}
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
