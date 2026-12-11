import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { readApiJson } from "./apiClient.js";
import { ReviewView } from "./ReviewView.jsx";
import { UNDO_DELETE_MS, isReadyToDecide, summarizeLibrary } from "./reviewModel.js";
import { createLibraryEventSubscriber } from "./liveEvents.js";
import { buildPlayRequestBody } from "./playbackRequest.js";
import { buildChildFolderPath, buildMoveDestinations, selectVisibleVideos, toggleSelection, visibleSelectedIds } from "./selectionModel.js";
import { isTranslationBusy, partitionTranslationSelection, translationTag } from "./translationModel.js";
import { SORT_ORDERS, buildRecursiveSearchScope, filterFavoriteVideos, filterVisibleItems } from "./videoFilters.js";

function readRoute() {
  const hash = window.location.hash || "#/";
  if (hash === "#/favorites") return { view: "favorites", dir: "." };
  if (hash === "#/review") return { view: "review", dir: "." };
  if (!hash.startsWith("#/folder/")) return { view: "folder", dir: "." };
  const encoded = hash.slice("#/folder/".length);
  try {
    return { view: "folder", dir: decodeURIComponent(encoded) || "." };
  } catch {
    return { view: "folder", dir: "." };
  }
}

function writeHashDir(dir) {
  window.location.hash = dir === "." ? "#/" : `#/folder/${encodeURIComponent(dir)}`;
}

function writeFavoritesHash() {
  window.location.hash = "#/favorites";
}

function writeReviewHash() {
  window.location.hash = "#/review";
}

function readSortOrder() {
  try {
    const value = window.localStorage.getItem("video-browser-sort-order");
    return Object.values(SORT_ORDERS).includes(value) ? value : SORT_ORDERS.LATEST;
  } catch {
    return SORT_ORDERS.LATEST;
  }
}

function readBlurThumbnails() {
  try {
    return window.localStorage.getItem("video-browser-blur-thumbnails") === "true";
  } catch {
    return false;
  }
}

function formatTime(value) {
  if (!value) return "Unknown time";
  return new Intl.DateTimeFormat("en", {
    dateStyle: "medium",
    timeStyle: "short"
  }).format(new Date(value));
}

const RELATIVE_TIME_UNITS = [
  ["year", 365 * 24 * 3600],
  ["month", 30 * 24 * 3600],
  ["week", 7 * 24 * 3600],
  ["day", 24 * 3600],
  ["hour", 3600],
  ["minute", 60]
];

export function formatRelativeTime(value, now = Date.now()) {
  if (!value) return "Unknown time";
  const seconds = (new Date(value).getTime() - now) / 1000;
  if (!Number.isFinite(seconds)) return "Unknown time";
  if (Math.abs(seconds) < 60) return "just now";
  const formatter = new Intl.RelativeTimeFormat("en", { numeric: "auto" });
  const [unit, unitSeconds] = RELATIVE_TIME_UNITS.find(([, size]) => Math.abs(seconds) >= size);
  return formatter.format(Math.round(seconds / unitSeconds), unit);
}

function formatDuration(seconds) {
  if (!Number.isFinite(seconds) || seconds <= 0) return "";
  const total = Math.round(seconds);
  const hours = Math.floor(total / 3600);
  const minutes = Math.floor((total % 3600) / 60);
  const remainingSeconds = total % 60;
  if (hours > 0) {
    return `${hours}:${String(minutes).padStart(2, "0")}:${String(remainingSeconds).padStart(2, "0")}`;
  }
  return `${minutes}:${String(remainingSeconds).padStart(2, "0")}`;
}

function formatPlayMeta(video) {
  if (!video.playCount) return "Unwatched";
  const playLabel = video.playCount === 1 ? "1 play" : `${video.playCount} plays`;
  return video.lastPlayedAt ? `${playLabel} · watched ${formatRelativeTime(video.lastPlayedAt)}` : playLabel;
}

function formatFolderLabel(dir) {
  return !dir || dir === "." ? "Root" : dir;
}

function buildBreadcrumbs(currentDir) {
  if (currentDir === ".") return [{ label: "Root", dir: "." }];
  const parts = currentDir.split("/");
  return [
    { label: "Root", dir: "." },
    ...parts.map((part, index) => ({
      label: part,
      dir: parts.slice(0, index + 1).join("/")
    }))
  ];
}

function TrashGlyph() {
  return <span className="trashGlyph" aria-hidden="true" />;
}

function FolderTile({
  folder,
  removing,
  renaming,
  error,
  onOpen,
  onRenameFolder,
  onRemoveFolder
}) {
  const busy = removing || renaming;
  return (
    <article className="folderTile">
      <button className="folderOpenButton" type="button" onClick={() => onOpen(folder.relativePath)}>
        <span className="folderIcon" aria-hidden="true" />
        <span className="folderName" title={folder.displayName}>{folder.displayName}</span>
        <span className="folderMeta">
          {folder.childFolderCount ? `${folder.childFolderCount} folders · ` : ""}{folder.childVideoCount} videos
        </span>
      </button>
      <div className="folderTileFooter">
        <CardActionMenu
          label={`More actions for folder ${folder.displayName}`}
          disabled={busy}
          items={[
            {
              key: "rename",
              className: "renameButton folderRenameButton",
              label: renaming ? "Renaming..." : "Rename",
              ariaLabel: `Rename folder ${folder.displayName}`,
              title: "Rename",
              disabled: busy,
              onSelect: () => onRenameFolder(folder)
            },
            {
              key: "remove",
              className: "removeButton folderRemoveButton",
              label: removing ? "Removing..." : "Move to Trash",
              ariaLabel: `Move folder ${folder.displayName} to Trash`,
              title: "Move to Trash",
              disabled: busy,
              danger: true,
              onSelect: () => onRemoveFolder(folder)
            }
          ]}
        />
      </div>
      {removing && <span className="folderStatus">Moving to Trash...</span>}
      {renaming && <span className="folderStatus">Renaming...</span>}
      {error && <span className="folderError">{error}</span>}
    </article>
  );
}

function usePrefersReducedMotion() {
  const [reducedMotion, setReducedMotion] = useState(false);

  useEffect(() => {
    if (!window.matchMedia) return;
    const mediaQuery = window.matchMedia("(prefers-reduced-motion: reduce)");
    const onChange = () => setReducedMotion(mediaQuery.matches);
    onChange();
    mediaQuery.addEventListener?.("change", onChange);
    return () => mediaQuery.removeEventListener?.("change", onChange);
  }, []);

  return reducedMotion;
}

function PrimarySnapshot({ video, previewing, reducedMotion }) {
  const snapshots = useMemo(() => (video.snapshots || []).filter(Boolean), [video.snapshots]);
  const [snapshotIndex, setSnapshotIndex] = useState(0);
  const duration = formatDuration(video.duration);

  useEffect(() => {
    setSnapshotIndex(0);
  }, [video.id]);

  useEffect(() => {
    if (!previewing || reducedMotion || snapshots.length <= 1) {
      setSnapshotIndex(0);
      return undefined;
    }

    const timer = window.setInterval(() => {
      setSnapshotIndex((current) => (current + 1) % snapshots.length);
    }, 700);
    return () => window.clearInterval(timer);
  }, [previewing, reducedMotion, snapshots.length]);

  const snapshot = snapshots[snapshotIndex] || "";

  return (
    <div className="primarySnapshot" aria-hidden="true">
      {snapshot && (
        <img
          src={snapshot}
          alt=""
          loading="lazy"
          onError={(event) => {
            event.currentTarget.hidden = true;
          }}
        />
      )}
      {video.translationStatus === "translated" && <span className="subtitleBadge">SUB</span>}
      {duration && <span className="durationBadge">{duration}</span>}
    </div>
  );
}

export function CardActionMenu({ label, disabled, busyLabel, items }) {
  const [open, setOpen] = useState(false);
  const rootRef = useRef(null);

  useEffect(() => {
    if (!open) return undefined;
    const onPointerDown = (event) => {
      if (!rootRef.current?.contains(event.target)) setOpen(false);
    };
    const onKeyDown = (event) => {
      if (event.key === "Escape") setOpen(false);
    };
    document.addEventListener("pointerdown", onPointerDown);
    document.addEventListener("keydown", onKeyDown);
    return () => {
      document.removeEventListener("pointerdown", onPointerDown);
      document.removeEventListener("keydown", onKeyDown);
    };
  }, [open]);

  useEffect(() => {
    if (disabled) setOpen(false);
  }, [disabled]);

  return (
    <div className={open ? "cardMenu open" : "cardMenu"} ref={rootRef}>
      <button
        className="cardMenuButton"
        type="button"
        aria-label={label}
        aria-haspopup="menu"
        aria-expanded={open ? "true" : "false"}
        title={busyLabel || "More actions"}
        onClick={() => setOpen((current) => !current)}
      >
        <span className="moreGlyph" aria-hidden="true" />
      </button>
      {open && (
        <div className="cardMenuList" role="menu">
          {items.map((item) => (
            <button
              key={item.key}
              className={item.danger ? `${item.className} danger` : item.className}
              type="button"
              role="menuitem"
              disabled={item.disabled}
              aria-label={item.ariaLabel}
              title={item.title}
              onClick={() => {
                setOpen(false);
                item.onSelect();
              }}
            >
              {item.danger && <TrashGlyph />}
              <span>{item.label}</span>
            </button>
          ))}
        </div>
      )}
    </div>
  );
}

function FavoriteGlyph() {
  return <span className="favoriteGlyph" aria-hidden="true" />;
}

export function VideoSelectControl({ fileName, selected, disabled, onChange }) {
  return (
    <label className="selectControl" title={selected ? "Selected" : "Select"}>
      <input
        type="checkbox"
        checked={selected}
        disabled={disabled}
        aria-label={selected ? `Deselect ${fileName}` : `Select ${fileName}`}
        onChange={(event) => onChange(event.target.checked)}
      />
      <span>{selected ? "Selected" : "Select"}</span>
    </label>
  );
}

function VideoCard({
  video,
  launching,
  removing,
  moving,
  renaming,
  translationBusy,
  selected,
  error,
  onPlay,
  onSelectVideo,
  onToggleFavorite,
  onMoveVideo,
  onRenameVideo,
  onRetranslateVideo,
  onRemoveVideo,
  onToggleKeep,
  reducedMotion,
  showLocation
}) {
  const [previewing, setPreviewing] = useState(false);
  const busy = removing || moving || renaming;
  const pathActionsDisabled = busy || translationBusy;
  // Translated is the common case, so it is shown as a thumbnail badge; only exceptions get a text tag.
  const tag = video.translationStatus === "translated" ? "" : translationTag(video);
  const busyLabel = translationBusy ? "Wait for translation to finish before moving, renaming, or removing" : "";

  function startPreview() {
    setPreviewing(true);
  }

  function stopPreview() {
    setPreviewing(false);
  }

  return (
    <article
      className={[
        "videoCard",
        previewing ? "previewing" : "",
        selected ? "selected" : "",
        translationBusy ? "translationBusy" : ""
      ].filter(Boolean).join(" ")}
      onMouseEnter={startPreview}
      onMouseMove={startPreview}
      onMouseLeave={stopPreview}
      onPointerEnter={startPreview}
      onPointerMove={startPreview}
      onPointerLeave={stopPreview}
      onFocusCapture={startPreview}
      onBlurCapture={stopPreview}
    >
      <VideoSelectControl
        fileName={video.fileName}
        selected={selected}
        disabled={busy}
        onChange={(checked) => onSelectVideo(video.id, checked)}
      />
      <button className="videoOpenButton" type="button" onClick={() => onPlay(video.id)}>
        <PrimarySnapshot video={video} previewing={previewing} reducedMotion={reducedMotion} />
        <span className="videoName" title={video.fileName}>{video.fileName}</span>
        <span className="videoMeta" title={`Modified ${formatTime(video.modifiedTime)}`}>
          {video.sizeLabel} · {formatRelativeTime(video.modifiedTime)}
        </span>
        <span
          className={video.playCount ? "playMeta" : "playMeta unwatched"}
          title={video.lastPlayedAt ? `Last played ${formatTime(video.lastPlayedAt)}` : undefined}
        >
          {formatPlayMeta(video)}
        </span>
        {showLocation && (
          <span className="videoPath" title={video.relativePath}>
            <span className="folderMini" aria-hidden="true" />
            {formatFolderLabel(video.parentDir)}
          </span>
        )}
        {(tag || video.keptAt || isReadyToDecide(video)) && (
          <span className="cardTags">
            {video.keptAt && <span className="stageTag kept">Kept</span>}
            {isReadyToDecide(video) && <span className="stageTag decide">Decide</span>}
            {tag && <span className={`translationTag ${video.translationStatus}`}>{tag}</span>}
          </span>
        )}
        {launching && <span className="cardStatus">Launching...</span>}
        {removing && <span className="cardStatus">Moving to Trash...</span>}
        {moving && <span className="cardStatus">Moving...</span>}
        {renaming && <span className="cardStatus">Renaming...</span>}
        {(error || video.translationError) && <span className="cardError">{error || video.translationError}</span>}
      </button>
      <div className="videoActions">
        <button
          className={video.favorite ? "favoriteButton active" : "favoriteButton"}
          type="button"
          disabled={busy}
          aria-pressed={video.favorite ? "true" : "false"}
          aria-label={video.favorite ? `Remove ${video.fileName} from favorites` : `Add ${video.fileName} to favorites`}
          title={video.favorite ? "Saved" : "Save"}
          onClick={() => onToggleFavorite(video.id, !video.favorite)}
        >
          <FavoriteGlyph />
        </button>
        <CardActionMenu
          label={`More actions for ${video.fileName}`}
          disabled={busy}
          busyLabel={busyLabel}
          items={[
            ...(video.translationEligible !== false && video.translationStatus !== "unsupported" ? [{
              key: "retranslate",
              className: "retranslateButton",
              label: "Re-translate",
              ariaLabel: `Re-translate ${video.fileName}`,
              title: "Generate fresh subtitles and replace them after success",
              disabled: pathActionsDisabled,
              onSelect: () => onRetranslateVideo(video)
            }] : []),
            {
              key: "keep",
              className: "keepButton",
              label: video.keptAt ? "Unkeep" : "Keep",
              ariaLabel: video.keptAt ? `Stop keeping ${video.fileName}` : `Keep ${video.fileName}`,
              title: video.keptAt ? "Return to the review queue" : "Mark as reviewed and kept",
              disabled: busy,
              onSelect: () => onToggleKeep(video, !video.keptAt)
            },
            {
              key: "move",
              className: "moveButton",
              label: moving ? "Moving..." : "Move to...",
              ariaLabel: `Move ${video.fileName}`,
              title: busyLabel || "Move",
              disabled: pathActionsDisabled,
              onSelect: () => onMoveVideo(video)
            },
            {
              key: "rename",
              className: "renameButton",
              label: renaming ? "Renaming..." : "Rename",
              ariaLabel: `Rename ${video.fileName}`,
              title: busyLabel || "Rename",
              disabled: pathActionsDisabled,
              onSelect: () => onRenameVideo(video)
            },
            {
              key: "remove",
              className: "removeButton",
              label: removing ? "Removing..." : "Move to Trash",
              ariaLabel: `Move ${video.fileName} to Trash`,
              title: busyLabel || "Move to Trash",
              disabled: pathActionsDisabled,
              danger: true,
              onSelect: () => onRemoveVideo(video)
            }
          ]}
        />
      </div>
    </article>
  );
}

export function VideoSectionActions({
  itemCount,
  eligibleCount,
  allVisibleSelected,
  batchAction,
  onTranslateEligible,
  onToggleSelectAll
}) {
  const queuing = batchAction === "translate";
  return (
    <div className="sectionActions">
      <span>{itemCount} videos</span>
      <button
        type="button"
        className="translateEligibleButton"
        aria-label={`Translate ${eligibleCount} eligible videos`}
        onClick={onTranslateEligible}
        disabled={Boolean(batchAction) || eligibleCount === 0}
      >
        {queuing ? "Queuing..." : `Translate eligible (${eligibleCount})`}
      </button>
      {itemCount > 0 ? (
        <button type="button" onClick={onToggleSelectAll} disabled={Boolean(batchAction)}>
          {allVisibleSelected ? "Clear all" : "Select all"}
        </button>
      ) : null}
    </div>
  );
}

function MoveDialog({
  request,
  destinations,
  customTargetDir,
  busy,
  onChooseDestination,
  onCustomTargetDirChange,
  onSubmitCustom,
  onClose
}) {
  if (!request) return null;
  const groups = destinations.reduce((accumulator, destination) => {
    if (!accumulator.has(destination.group)) accumulator.set(destination.group, []);
    accumulator.get(destination.group).push(destination);
    return accumulator;
  }, new Map());

  return (
    <div className="dialogBackdrop" role="presentation" onMouseDown={(event) => {
      if (event.target === event.currentTarget && !busy) onClose();
    }}>
      <section className="moveDialog" role="dialog" aria-modal="true" aria-labelledby="move-dialog-title">
        <div className="dialogHeader">
          <h2 id="move-dialog-title">{request.title}</h2>
          <button type="button" onClick={onClose} disabled={busy} aria-label="Close move dialog">Close</button>
        </div>
        {groups.size > 0 && (
          <div className="destinationGroups">
            {[...groups.entries()].map(([groupName, groupDestinations]) => (
              <section className="destinationGroup" key={groupName}>
                <h3>{groupName}</h3>
                <div className="destinationList">
                  {groupDestinations.map((destination) => (
                    <button
                      className="destinationButton"
                      type="button"
                      key={destination.relativePath}
                      disabled={busy}
                      onClick={() => onChooseDestination(destination.relativePath)}
                    >
                      <span className="destinationName">{destination.label}</span>
                      <span className="destinationPath">{destination.relativePath === "." ? "Root" : destination.relativePath}</span>
                    </button>
                  ))}
                </div>
              </section>
            ))}
          </div>
        )}
        <form className="customMoveForm" onSubmit={onSubmitCustom}>
          <label>
            <span>Custom path</span>
            <input
              value={customTargetDir}
              onChange={(event) => onCustomTargetDirChange(event.target.value)}
              disabled={busy}
              autoFocus={!destinations.length}
            />
          </label>
          <div className="dialogActions">
            <button type="button" onClick={onClose} disabled={busy}>Cancel</button>
            <button type="submit" disabled={busy}>{busy ? "Moving..." : "Move"}</button>
          </div>
        </form>
      </section>
    </div>
  );
}

function statusLabel(state, refreshing, liveStatus) {
  if (refreshing) return "Scanning";
  if (liveStatus.label) return liveStatus.label;
  if (state?.scan?.status === "ready") return "Ready";
  return "Loading";
}

export function App() {
  const [route, setRoute] = useState(readRoute);
  const [state, setState] = useState(null);
  const [query, setQuery] = useState("");
  const [loading, setLoading] = useState(true);
  const [refreshing, setRefreshing] = useState(false);
  const [pageError, setPageError] = useState("");
  const [pageNotice, setPageNotice] = useState({ message: "", tone: "info" });
  const [launchingId, setLaunchingId] = useState("");
  const [removingKey, setRemovingKey] = useState("");
  const [movingKey, setMovingKey] = useState("");
  const [renamingKey, setRenamingKey] = useState("");
  const [batchAction, setBatchAction] = useState("");
  const [selectedVideoIds, setSelectedVideoIds] = useState(() => new Set());
  const [moveRequest, setMoveRequest] = useState(null);
  const [customMoveTarget, setCustomMoveTarget] = useState("");
  const [cardErrors, setCardErrors] = useState({});
  const [folderErrors, setFolderErrors] = useState({});
  const [liveStatus, setLiveStatus] = useState({ label: "Connecting", tone: "muted" });
  const [sortOrder, setSortOrderState] = useState(readSortOrder);
  const [mutePlayback, setMutePlayback] = useState(null);
  const [audioOutput, setAudioOutput] = useState({ name: "Unknown output", defaultMute: true });
  const [recursiveView, setRecursiveView] = useState(false);
  const [blurThumbnails, setBlurThumbnailsState] = useState(readBlurThumbnails);
  const [translatorRuntime, setTranslatorRuntime] = useState(null);
  const [pendingDeletes, setPendingDeletes] = useState([]);
  const pendingDeleteTimersRef = useRef(new Map());
  const currentDir = route.dir;
  const isFavoritesView = route.view === "favorites";
  const isReviewView = route.view === "review";
  const activeRecursive = !isFavoritesView && !isReviewView && recursiveView;
  const currentDirRef = useRef(currentDir);
  const recursiveViewRef = useRef(activeRecursive);
  const reducedMotion = usePrefersReducedMotion();

  useEffect(() => {
    const controller = new AbortController();
    let pending = false;
    const refreshAudioOutput = async () => {
      if (pending || document.visibilityState === "hidden") return;
      pending = true;
      try {
        const response = await fetch("/api/audio-output", { signal: controller.signal });
        const output = await readApiJson(response, "Audio output detection failed.");
        if (!controller.signal.aborted) setAudioOutput(output);
      } catch {
        if (!controller.signal.aborted) setAudioOutput({ name: "Unknown output", defaultMute: true });
      } finally {
        pending = false;
      }
    };
    void refreshAudioOutput();
    const timer = window.setInterval(refreshAudioOutput, 5000);
    window.addEventListener("focus", refreshAudioOutput);
    document.addEventListener("visibilitychange", refreshAudioOutput);
    return () => {
      controller.abort();
      window.clearInterval(timer);
      window.removeEventListener("focus", refreshAudioOutput);
      document.removeEventListener("visibilitychange", refreshAudioOutput);
    };
  }, []);

  useEffect(() => {
    const onHashChange = () => setRoute(readRoute());
    window.addEventListener("hashchange", onHashChange);
    return () => window.removeEventListener("hashchange", onHashChange);
  }, []);

  function setSortOrder(nextSortOrder) {
    setSortOrderState(nextSortOrder);
    try {
      window.localStorage.setItem("video-browser-sort-order", nextSortOrder);
    } catch {
      // Sorting still works for this session when localStorage is unavailable.
    }
  }

  const setBlurThumbnails = useCallback((nextValue) => {
    setBlurThumbnailsState(nextValue);
    try {
      window.localStorage.setItem("video-browser-blur-thumbnails", String(nextValue));
    } catch {
      // Blur still works for this session when localStorage is unavailable.
    }
  }, []);

  useEffect(() => {
    const onKeyDown = (event) => {
      if (event.key !== "b" || event.metaKey || event.ctrlKey || event.altKey) return;
      const target = event.target;
      if (target instanceof HTMLElement && (target.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName))) return;
      setBlurThumbnails(!blurThumbnails);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [blurThumbnails, setBlurThumbnails]);

  useEffect(() => {
    const flushPendingDeletes = () => {
      for (const { video, timer } of pendingDeleteTimersRef.current.values()) {
        window.clearTimeout(timer);
        postTrashVideo(video.id, { keepalive: true }).catch(() => {});
      }
      pendingDeleteTimersRef.current.clear();
    };
    window.addEventListener("pagehide", flushPendingDeletes);
    return () => window.removeEventListener("pagehide", flushPendingDeletes);
  }, []);

  const latestUndoableDelete = pendingDeletes.filter((entry) => !entry.committing).at(-1);

  useEffect(() => {
    if (!latestUndoableDelete) return undefined;
    const onKeyDown = (event) => {
      const undoChord = (event.metaKey || event.ctrlKey) && event.key === "z";
      const undoKey = event.key === "u" && !event.metaKey && !event.ctrlKey && !event.altKey;
      if (!undoChord && !undoKey) return;
      const target = event.target;
      if (target instanceof HTMLElement && (target.isContentEditable || ["INPUT", "TEXTAREA"].includes(target.tagName))) return;
      event.preventDefault();
      undoDelete(latestUndoableDelete.video.id);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [latestUndoableDelete]);

  useEffect(() => {
    if (!pageNotice.message || pageNotice.tone === "error" || pageNotice.tone === "warning") return undefined;
    const timer = window.setTimeout(() => {
      setPageNotice((current) => (current === pageNotice ? { message: "", tone: "info" } : current));
    }, 6000);
    return () => window.clearTimeout(timer);
  }, [pageNotice]);

  useEffect(() => {
    currentDirRef.current = currentDir;
  }, [currentDir]);

  useEffect(() => {
    recursiveViewRef.current = activeRecursive;
  }, [activeRecursive]);

  const load = useCallback(async (dir, { silent = false, recursive = false } = {}) => {
    if (!silent) setLoading(true);
    setPageError("");
    try {
      const params = new URLSearchParams({ dir });
      if (recursive) params.set("recursive", "true");
      const response = await fetch(`/api/state?${params.toString()}`);
      const body = await readApiJson(response, "Unable to load library.");
      setState(body);
    } catch (error) {
      setPageError(error.message);
    } finally {
      if (!silent) setLoading(false);
    }
  }, []);

  useEffect(() => {
    load(currentDir, { recursive: activeRecursive });
  }, [activeRecursive, currentDir, route.view, load]);

  useEffect(() => {
    const refreshTranslationState = () => load(currentDirRef.current, {
      silent: true,
      recursive: recursiveViewRef.current
    });
    const subscription = createLibraryEventSubscriber({
      onConnected: () => {
        setLiveStatus({ label: "Live", tone: "ready" });
      },
      onScanStart: (payload) => {
        setRefreshing(true);
        setLiveStatus({ label: payload.reason === "watch" ? "Library changed" : "Scanning", tone: "active" });
      },
      onScanComplete: async (payload) => {
        setRefreshing(false);
        setLiveStatus({
          label: payload.reason === "watch" ? "Updated just now" : "Refresh complete",
          tone: "ready"
        });
        await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
      },
      onScanError: (payload) => {
        setRefreshing(false);
        setLiveStatus({ label: payload.message || "Scan failed", tone: "error" });
      },
      onTranslationUpdate: refreshTranslationState,
      onTranslationError: (payload) => {
        setPageNotice({ message: payload.message || "Translation failed.", tone: "error" });
      },
      onTranslationRuntime: (payload) => {
        const action = payload.action === "reused"
          ? "Reusing"
          : payload.action === "remote" ? "Using" : "Started";
        const endpoint = typeof payload.baseUrl === "string"
          ? payload.baseUrl.replace(/^https?:\/\//, "").replace(/\/v1$/, "")
          : "local endpoint";
        const model = typeof payload.model === "string" ? payload.model : "translator";
        setTranslatorRuntime({ model, endpoint });
        setPageNotice({ message: `${action} ${model} at ${endpoint}`, tone: "info" });
      },
      onTranslationIdle: refreshTranslationState,
      onConnectionError: () => {
        setLiveStatus((current) => current.tone === "ready" ? current : { label: "Reconnecting", tone: "muted" });
      }
    });

    return () => subscription.close();
  }, [load]);

  async function refresh() {
    setRefreshing(true);
    setPageError("");
    try {
      const response = await fetch("/api/scan", { method: "POST" });
      await readApiJson(response, "Refresh failed.");
      await load(currentDirRef.current, { recursive: recursiveViewRef.current });
    } catch (error) {
      setPageError(error.message);
    } finally {
      setRefreshing(false);
    }
  }

  async function play(id) {
    setLaunchingId(id);
    setCardErrors((errors) => ({ ...errors, [id]: "" }));
    try {
      const response = await fetch("/api/play", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify(buildPlayRequestBody(id, { mute: mutePlayback, sortOrder, recursive: activeRecursive }))
      });
      const result = await readApiJson(response, "Playback failed.");
      if (result.audioOutput) setAudioOutput(result.audioOutput);
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setCardErrors((errors) => ({ ...errors, [id]: error.message }));
    } finally {
      window.setTimeout(() => {
        setLaunchingId((current) => (current === id ? "" : current));
      }, 700);
    }
  }

  async function toggleFavorite(id, favorite) {
    setCardErrors((errors) => ({ ...errors, [id]: "" }));
    try {
      const response = await fetch("/api/favorite", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ id, favorite })
      });
      const body = await readApiJson(response, "Favorite update failed.");
      setState((current) => {
        if (!current) return current;
        const patch = {
          favorite: Boolean(body.video?.favorite),
          playCount: body.video?.playCount || 0,
          lastPlayedAt: body.video?.lastPlayedAt || null
        };
        const updateVideo = (video) => (video.id === id ? { ...video, ...patch } : video);
        return {
          ...current,
          videos: (current.videos || []).map(updateVideo),
          allVideos: (current.allVideos || []).map(updateVideo)
        };
      });
    } catch (error) {
      setCardErrors((errors) => ({ ...errors, [id]: error.message }));
    }
  }

  function patchVideoState(id, patch) {
    setState((current) => {
      if (!current) return current;
      const updateVideo = (video) => (video.id === id ? { ...video, ...patch } : video);
      return {
        ...current,
        videos: (current.videos || []).map(updateVideo),
        allVideos: (current.allVideos || []).map(updateVideo)
      };
    });
  }

  async function toggleKeep(video, kept) {
    setCardErrors((errors) => ({ ...errors, [video.id]: "" }));
    try {
      const response = await fetch("/api/keep", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ id: video.id, kept })
      });
      const body = await readApiJson(response, "Keep update failed.");
      patchVideoState(video.id, { keptAt: body.video?.keptAt || null });
    } catch (error) {
      setCardErrors((errors) => ({ ...errors, [video.id]: error.message }));
      setPageNotice({ message: error.message, tone: "error" });
    }
  }

  function postTrashVideo(id, { keepalive = false } = {}) {
    return fetch("/api/trash", {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ type: "video", id }),
      keepalive
    });
  }

  async function commitDelete(video) {
    pendingDeleteTimersRef.current.delete(video.id);
    setPendingDeletes((entries) => entries.map((entry) => (
      entry.video.id === video.id ? { ...entry, committing: true } : entry
    )));
    try {
      await readApiJson(await postTrashVideo(video.id), "Remove failed.");
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setPageNotice({ message: `Could not move "${video.fileName}" to Trash: ${error.message}`, tone: "error" });
    } finally {
      setPendingDeletes((entries) => entries.filter((entry) => entry.video.id !== video.id));
    }
  }

  // Deletes wait out an undo window instead of asking for confirmation, so triage stays one keystroke.
  function queueDelete(video) {
    if (pendingDeleteTimersRef.current.has(video.id)) return;
    if (isTranslationBusy(video)) {
      setPageNotice({ message: "Translation is queued or running. Wait for it to finish before removing this video.", tone: "error" });
      return;
    }
    const timer = window.setTimeout(() => commitDelete(video), UNDO_DELETE_MS);
    pendingDeleteTimersRef.current.set(video.id, { video, timer });
    setPendingDeletes((entries) => [...entries, { video, expiresAt: Date.now() + UNDO_DELETE_MS, committing: false }]);
  }

  function undoDelete(id) {
    const pending = pendingDeleteTimersRef.current.get(id);
    if (!pending) return;
    window.clearTimeout(pending.timer);
    pendingDeleteTimersRef.current.delete(id);
    setPendingDeletes((entries) => entries.filter((entry) => entry.video.id !== id));
  }

  async function trashFolder(folder) {
    const confirmed = window.confirm(`Move folder "${folder.displayName}" and everything inside it to Trash?`);
    if (!confirmed) return;
    const removing = `folder:${folder.relativePath}`;
    setRemovingKey(removing);
    setFolderErrors((errors) => ({ ...errors, [folder.relativePath]: "" }));
    try {
      const response = await fetch("/api/trash", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ type: "folder", relativePath: folder.relativePath })
      });
      await readApiJson(response, "Remove failed.");
      const activeDir = currentDirRef.current;
      if (activeDir === folder.relativePath || activeDir.startsWith(`${folder.relativePath}/`)) {
        writeHashDir(".");
      } else {
        await load(activeDir, { silent: true, recursive: recursiveViewRef.current });
      }
    } catch (error) {
      setFolderErrors((errors) => ({ ...errors, [folder.relativePath]: error.message }));
    } finally {
      setRemovingKey((current) => (current === removing ? "" : current));
    }
  }

  function moveVideo(video) {
    setMoveRequest({
      kind: "single",
      ids: [video.id],
      video,
      title: `Move ${video.fileName}`
    });
    setCustomMoveTarget(video.parentDir || ".");
    setPageError("");
  }

  async function moveSingleVideoToDir(video, targetDir) {
    const moving = `video:${video.id}`;
    setMovingKey(moving);
    setCardErrors((errors) => ({ ...errors, [video.id]: "" }));
    setPageError("");
    try {
      const response = await fetch("/api/move", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ type: "video", id: video.id, targetDir })
      });
      await readApiJson(response, "Move failed.");
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setCardErrors((errors) => ({ ...errors, [video.id]: error.message }));
    } finally {
      setMovingKey((current) => (current === moving ? "" : current));
    }
  }

  async function renameVideo(video) {
    const nextName = window.prompt(`Rename "${video.fileName}"`, video.fileName);
    if (nextName === null) return;
    const trimmedName = nextName.trim();
    if (!trimmedName || trimmedName === video.fileName) return;
    const renaming = `video:${video.id}`;
    setRenamingKey(renaming);
    setCardErrors((errors) => ({ ...errors, [video.id]: "" }));
    try {
      const response = await fetch("/api/rename", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ type: "video", id: video.id, newName: trimmedName })
      });
      await readApiJson(response, "Rename failed.");
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setCardErrors((errors) => ({ ...errors, [video.id]: error.message }));
    } finally {
      setRenamingKey((current) => (current === renaming ? "" : current));
    }
  }

  async function renameFolder(folder) {
    const nextName = window.prompt(`Rename folder "${folder.displayName}"`, folder.displayName);
    if (nextName === null) return;
    const trimmedName = nextName.trim();
    if (!trimmedName || trimmedName === folder.displayName) return;
    const renaming = `folder:${folder.relativePath}`;
    setRenamingKey(renaming);
    setFolderErrors((errors) => ({ ...errors, [folder.relativePath]: "" }));
    try {
      const response = await fetch("/api/rename", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ type: "folder", relativePath: folder.relativePath, newName: trimmedName })
      });
      const body = await readApiJson(response, "Rename failed.");
      const activeDir = currentDirRef.current;
      if (activeDir === folder.relativePath || activeDir.startsWith(`${folder.relativePath}/`)) {
        const suffix = activeDir === folder.relativePath ? "" : activeDir.slice(folder.relativePath.length);
        writeHashDir(`${body.relativePath}${suffix}`);
      } else {
        await load(activeDir, { silent: true, recursive: recursiveViewRef.current });
      }
    } catch (error) {
      setFolderErrors((errors) => ({ ...errors, [folder.relativePath]: error.message }));
    } finally {
      setRenamingKey((current) => (current === renaming ? "" : current));
    }
  }

  const pendingDeleteIds = useMemo(
    () => new Set(pendingDeletes.map((entry) => entry.video.id)),
    [pendingDeletes]
  );

  const filtered = useMemo(() => {
    const searching = query.trim().length > 0;
    const recursiveScope = !isFavoritesView && searching
      ? buildRecursiveSearchScope({
          currentDir,
          folders: state?.allFolders || [],
          videos: state?.allVideos || []
        })
      : null;
    const folders = isFavoritesView || activeRecursive && !searching
      ? []
      : recursiveScope?.folders || state?.folders || [];
    const videos = isFavoritesView
      ? filterFavoriteVideos(state?.allVideos || [], { sortOrder })
      : recursiveScope?.videos || state?.videos || [];
    const visibleVideos = pendingDeleteIds.size ? videos.filter((video) => !pendingDeleteIds.has(video.id)) : videos;
    return filterVisibleItems({ folders, videos: visibleVideos, query, sortOrder });
  }, [activeRecursive, currentDir, isFavoritesView, pendingDeleteIds, query, sortOrder, state]);

  const reviewVideos = useMemo(() => {
    const needle = query.trim().toLowerCase();
    return (state?.allVideos || []).filter((video) => (
      !pendingDeleteIds.has(video.id)
      && (!needle || video.fileName.toLowerCase().includes(needle))
    ));
  }, [pendingDeleteIds, query, state]);

  const selectedIdsInView = useMemo(
    () => visibleSelectedIds(selectedVideoIds, filtered.videos),
    [filtered.videos, selectedVideoIds]
  );
  const selectedCount = selectedIdsInView.length;
  const allVisibleSelected = filtered.videos.length > 0 && selectedCount === filtered.videos.length;
  const eligibleVideoIdsInView = useMemo(() => partitionTranslationSelection(
    filtered.videos.map((video) => video.id),
    filtered.videos
  ).eligibleIds, [filtered.videos]);
  const selectedContainsTranslationBusy = useMemo(() => {
    const selected = new Set(selectedIdsInView);
    return filtered.videos.some((video) => selected.has(video.id) && isTranslationBusy(video));
  }, [filtered.videos, selectedIdsInView]);
  const moveRequestTranslationBusy = useMemo(() => {
    if (!moveRequest) return false;
    const videosById = new Map((state?.allVideos || []).map((video) => [video.id, video]));
    return moveRequest.ids.some((id) => isTranslationBusy(videosById.get(id)));
  }, [moveRequest, state]);

  useEffect(() => {
    if (!moveRequestTranslationBusy) return;
    setMoveRequest(null);
    setCustomMoveTarget("");
    setPageNotice({
      message: "Translation is queued or running. Wait for it to finish before moving this item.",
      tone: "error"
    });
  }, [moveRequestTranslationBusy]);

  useEffect(() => {
    setSelectedVideoIds((current) => {
      const visible = new Set(filtered.videos.map((video) => video.id).filter(Boolean));
      const next = new Set([...current].filter((id) => visible.has(id)));
      return next.size === current.size ? current : next;
    });
  }, [filtered.videos]);

  function selectVideo(id, selected) {
    setSelectedVideoIds((current) => toggleSelection(current, id, selected));
  }

  function selectAllVisible(selected) {
    setSelectedVideoIds(selected ? selectVisibleVideos(filtered.videos) : new Set());
  }

  function clearSelection() {
    setSelectedVideoIds(new Set());
  }

  async function batchMoveVideos(ids, targetDir) {
    const cleanIds = [...new Set(ids)].filter(Boolean);
    if (!cleanIds.length) return;
    setBatchAction("move");
    setPageError("");
    try {
      const response = await fetch("/api/batch/move", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ ids: cleanIds, targetDir })
      });
      await readApiJson(response, "Move failed.");
      clearSelection();
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setPageError(error.message);
    } finally {
      setBatchAction("");
    }
  }

  async function batchTrashVideos(ids) {
    const cleanIds = [...new Set(ids)].filter(Boolean);
    if (!cleanIds.length) return;
    const confirmed = window.confirm(`Move ${cleanIds.length} videos and matching subtitles to Trash?`);
    if (!confirmed) return;
    setBatchAction("trash");
    setPageError("");
    try {
      const response = await fetch("/api/batch/trash", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ ids: cleanIds })
      });
      await readApiJson(response, "Remove failed.");
      clearSelection();
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setPageError(error.message);
    } finally {
      setBatchAction("");
    }
  }

  async function batchTranslateVideos(ids, { retranslate = false } = {}) {
    if (batchAction) return;
    const cleanIds = [...new Set(ids)].filter(Boolean);
    if (!cleanIds.length) return;
    const selected = new Set(cleanIds);
    const selectedVideos = filtered.videos.filter((video) => selected.has(video.id));
    const { eligibleIds } = partitionTranslationSelection(cleanIds, selectedVideos, { retranslate });
    const locallyTranslatedIds = selectedVideos
      .filter((video) => !retranslate && video.translationStatus === "translated")
      .map((video) => video.id);
    const locallyUnsupportedIds = selectedVideos
      .filter((video) => video.translationStatus === "unsupported")
      .map((video) => video.id);
    const locallyBusyIds = selectedVideos
      .filter(isTranslationBusy)
      .map((video) => video.id);

    if (!eligibleIds.length) {
      const body = {
        queued: [],
        skippedTranslated: locallyTranslatedIds,
        skippedUnsupported: locallyUnsupportedIds,
        skippedDuplicate: locallyBusyIds,
        failures: []
      };
      setPageNotice({
        message: `Queued ${body.queued?.length || 0} · Skipped ${body.skippedTranslated?.length || 0} translated · Skipped ${body.skippedUnsupported?.length || 0} unsupported · Skipped ${body.skippedDuplicate?.length || 0} busy · Failed ${body.failures?.length || 0}`,
        tone: "info"
      });
      return;
    }

    setBatchAction(retranslate ? "retranslate" : "translate");
    setPageNotice({ message: "", tone: "info" });
    try {
      const response = await fetch("/api/batch/translate", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ ids: eligibleIds, ...(retranslate ? { retranslate: true } : {}) })
      });
      const responseBody = await readApiJson(response, "Translation submission failed.");
      const body = {
        ...responseBody,
        skippedTranslated: [...locallyTranslatedIds, ...(responseBody.skippedTranslated || [])],
        skippedUnsupported: [...locallyUnsupportedIds, ...(responseBody.skippedUnsupported || [])],
        skippedDuplicate: [...locallyBusyIds, ...(responseBody.skippedDuplicate || [])]
      };
      setPageNotice({
        message: `Queued ${body.queued?.length || 0} · Skipped ${body.skippedTranslated?.length || 0} translated · Skipped ${body.skippedUnsupported?.length || 0} unsupported · Skipped ${body.skippedDuplicate?.length || 0} busy · Failed ${body.failures?.length || 0}`,
        tone: body.failures?.length ? "warning" : "success"
      });
      clearSelection();
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setPageNotice({ message: error.message, tone: "error" });
    } finally {
      setBatchAction("");
    }
  }

  async function batchCreateFolderAndMoveVideos(ids, parentDir, folderName) {
    const cleanIds = [...new Set(ids)].filter(Boolean);
    if (!cleanIds.length) return;
    const targetDir = buildChildFolderPath(parentDir, folderName);
    if (!targetDir) {
      setPageError("Folder name must not contain folder separators.");
      return;
    }
    setBatchAction("create-folder");
    setPageError("");
    try {
      const response = await fetch("/api/batch/create-folder", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ ids: cleanIds, parentDir, folderName: folderName.trim() })
      });
      await readApiJson(response, "Create folder failed.");
      clearSelection();
      await load(currentDirRef.current, { silent: true, recursive: recursiveViewRef.current });
    } catch (error) {
      setPageError(error.message);
    } finally {
      setBatchAction("");
    }
  }

  function openMoveDialogForSelection() {
    if (!selectedCount) return;
    setMoveRequest({
      kind: "batch",
      ids: selectedIdsInView,
      title: `Move ${selectedCount} selected`
    });
    setCustomMoveTarget(currentDirRef.current || ".");
    setPageError("");
  }

  function createFolderFromSelection() {
    if (!selectedCount) return;
    const parentDir = currentDirRef.current || ".";
    const parentLabel = parentDir === "." ? "Root" : parentDir;
    const folderName = window.prompt(
      `Create a folder under ${parentLabel} and move ${selectedCount} selected videos into it.`,
      "New Folder"
    );
    if (folderName === null) return;
    batchCreateFolderAndMoveVideos(selectedIdsInView, parentDir, folderName);
  }

  function closeMoveDialog() {
    if (batchAction === "move" || movingKey) return;
    setMoveRequest(null);
    setCustomMoveTarget("");
  }

  async function submitMoveDestination(targetDir) {
    if (!moveRequest) return;
    if (moveRequestTranslationBusy) {
      setMoveRequest(null);
      setCustomMoveTarget("");
      setPageNotice({
        message: "Translation is queued or running. Wait for it to finish before moving this item.",
        tone: "error"
      });
      return;
    }
    const cleanTargetDir = targetDir.trim() || ".";
    const request = moveRequest;
    setMoveRequest(null);
    setCustomMoveTarget("");
    if (request.kind === "single" && request.video) {
      await moveSingleVideoToDir(request.video, cleanTargetDir);
    } else {
      await batchMoveVideos(request.ids, cleanTargetDir);
    }
  }

  function submitCustomMoveDestination(event) {
    event.preventDefault();
    submitMoveDestination(customMoveTarget);
  }

  const moveDestinations = useMemo(() => buildMoveDestinations({
    currentDir,
    folders: state?.folders || [],
    allFolders: state?.allFolders || []
  }), [currentDir, state]);

  const breadcrumbs = isReviewView
    ? [{ label: "Review", dir: "review" }]
    : isFavoritesView ? [{ label: "Favorites", dir: "favorites" }] : buildBreadcrumbs(currentDir);
  const librarySummary = summarizeLibrary(state?.allVideos || []);
  const scan = state?.scan;
  const watcher = state?.watcher;
  const activeStatus = statusLabel(state, refreshing, liveStatus);
  const favoriteCount = (state?.allVideos || []).filter((video) => video.favorite).length;
  const storage = state?.storage;
  const storageRatio = storage?.total > 0 ? Math.min(1, storage.used / storage.total) : null;
  const searching = query.trim().length > 0;
  const showVideoLocation = isFavoritesView || activeRecursive || searching;

  return (
    <main className={blurThumbnails ? "appFrame blurThumbnails" : "appFrame"}>
      <header className="topbar">
        <div className="brandBlock">
          <span className="menuGlyph" aria-hidden="true" />
          <span className="brandMark" aria-hidden="true" />
          <div className="brandCopy">
            <h1>Video Browser</h1>
            <p>{state?.libraryRoot || "Resolving library root..."}</p>
          </div>
        </div>
        <div className="searchBox">
          <input
            aria-label="Search current folder"
            value={query}
            onChange={(event) => setQuery(event.target.value)}
            placeholder={isReviewView ? "Filter review queue" : isFavoritesView ? "Search favorites" : "Search this folder"}
          />
        </div>
        <div className="topbarActions">
          {translatorRuntime && (
            <span
              className="translatorBadge"
              title={`Translator ${translatorRuntime.model} at ${translatorRuntime.endpoint}`}
            >
              <span className="statusDot" aria-hidden="true" />
              {translatorRuntime.model}
            </span>
          )}
          <span className={`liveBadge ${liveStatus.tone}`}>{activeStatus}</span>
          <button type="button" onClick={refresh} disabled={refreshing}>
            {refreshing ? "Refreshing..." : "Refresh"}
          </button>
        </div>
      </header>

      <div className="layout">
        <aside className="sideRail" aria-label="Library navigation">
          <button
            type="button"
            className={!isFavoritesView && !isReviewView && currentDir === "." ? "railItem active" : "railItem"}
            aria-label="Home"
            onClick={() => writeHashDir(".")}
          >
            <span className="railIcon homeIcon" aria-hidden="true" />
            <span>Home</span>
          </button>
          <button
            type="button"
            className={isReviewView ? "railItem active" : "railItem"}
            aria-label="Review"
            onClick={writeReviewHash}
          >
            <span className="railIcon reviewIcon" aria-hidden="true" />
            <span>Review</span>
            {librarySummary.decidingCount > 0 && (
              <span
                className={librarySummary.readyCount ? "railCount attention" : "railCount"}
                title={`${librarySummary.decidingCount} played and undecided · ${librarySummary.readyCount} ready to decide`}
              >
                {librarySummary.decidingCount}
              </span>
            )}
          </button>
          <button
            type="button"
            className={isFavoritesView ? "railItem active" : "railItem"}
            aria-label="Favorites"
            onClick={writeFavoritesHash}
          >
            <span className="railIcon favoriteIcon" aria-hidden="true" />
            <span>Favorites</span>
            {favoriteCount > 0 && <span className="railCount">{favoriteCount}</span>}
          </button>
          <div className="railDivider" />
          <div className="railLabel">Folders</div>
          {!isFavoritesView && !isReviewView && breadcrumbs.slice(1).map((crumb) => (
            <button
              key={crumb.dir}
              type="button"
              className={crumb.dir === currentDir ? "railItem active" : "railItem"}
              onClick={() => writeHashDir(crumb.dir)}
            >
              <span className="railIcon folderMini" aria-hidden="true" />
              <span>{crumb.label}</span>
            </button>
          ))}
          <div className="railDivider" />
          <div className="railStats">
            <span>{scan?.accepted || 0} videos in library</span>
            {scan?.excluded ? <span>{scan.excluded} excluded</span> : null}
            {scan?.skipped ? (
              <span title="Hidden files, partial downloads, and non-video files ignored by the scanner">
                {scan.skipped} other files ignored
              </span>
            ) : null}
            <span className={watcher?.enabled ? "watchState on" : "watchState"}>
              {watcher?.enabled ? "Auto update on" : "Auto update off"}
            </span>
          </div>
          {storage && (
            <div
              className={storageRatio >= 0.9 ? "storageMeter critical" : storageRatio >= 0.8 ? "storageMeter warning" : "storageMeter"}
              title={storage.availableLabel ? `${storage.availableLabel} available` : undefined}
            >
              <div className="storageTrack" aria-hidden="true">
                <span style={{ width: `${Math.round((storageRatio || 0) * 100)}%` }} />
              </div>
              <span>{storage.usedLabel} of {storage.totalLabel} used</span>
            </div>
          )}
        </aside>

        <div className="contentPane">
          <nav className="breadcrumbs" aria-label="Breadcrumb">
            {breadcrumbs.map((crumb, index) => (
              <button
                key={crumb.dir}
                type="button"
                onClick={() => isReviewView ? writeReviewHash() : isFavoritesView ? writeFavoritesHash() : writeHashDir(crumb.dir)}
              >
                {crumb.label}
                {index < breadcrumbs.length - 1 ? " /" : ""}
              </button>
            ))}
          </nav>

          {!isReviewView && <div className="toolbar" aria-label="View options">
            <div className="sortControl" role="group" aria-label="Sort order">
              <button
                type="button"
                className={sortOrder === SORT_ORDERS.LATEST ? "active" : ""}
                aria-pressed={sortOrder === SORT_ORDERS.LATEST ? "true" : "false"}
                onClick={() => setSortOrder(SORT_ORDERS.LATEST)}
              >
                Latest
              </button>
              <button
                type="button"
                className={sortOrder === SORT_ORDERS.NAME ? "active" : ""}
                aria-pressed={sortOrder === SORT_ORDERS.NAME ? "true" : "false"}
                onClick={() => setSortOrder(SORT_ORDERS.NAME)}
              >
                Name
              </button>
            </div>
            {!isFavoritesView && (
              <label className="toggleControl" title="Show videos from every subfolder">
                <input
                  type="checkbox"
                  checked={activeRecursive}
                  onChange={(event) => setRecursiveView(event.target.checked)}
                />
                <span>Include subfolders</span>
              </label>
            )}
            <span className="toolbarDivider" aria-hidden="true" />
            <label className="muteControl" title={`${mutePlayback === null ? "Automatic" : "Manual"}: ${audioOutput.name}. Speakers and unknown outputs start muted; recognized headphones start with sound.`}>
              <input
                type="checkbox"
                checked={mutePlayback ?? audioOutput.defaultMute}
                onChange={(event) => setMutePlayback(event.target.checked)}
              />
              <span>Play muted{mutePlayback === null ? " (Auto)" : ""}</span>
            </label>
            {mutePlayback !== null && <button type="button" className="audioAutoButton" onClick={() => setMutePlayback(null)} title="Choose the default from the current audio output">Auto audio</button>}
            <label className="toggleControl" title="Blur thumbnails until hovered (shortcut: B)">
              <input
                type="checkbox"
                checked={blurThumbnails}
                onChange={(event) => setBlurThumbnails(event.target.checked)}
              />
              <span>Blur thumbnails</span>
            </label>
          </div>}

          {selectedCount > 0 && !isReviewView && (
            <div className="bulkActionBar" aria-live="polite">
              <span>{selectedCount} selected</span>
              <button type="button" onClick={() => batchTranslateVideos(selectedIdsInView)} disabled={Boolean(batchAction)}>
                {batchAction === "translate" ? "Queuing..." : "Translate"}
              </button>
              <button type="button" onClick={() => batchTranslateVideos(selectedIdsInView, { retranslate: true })} disabled={Boolean(batchAction)} title="Generate fresh subtitles and replace them after success">
                {batchAction === "retranslate" ? "Queuing..." : "Re-translate"}
              </button>
              <button type="button" onClick={openMoveDialogForSelection} disabled={Boolean(batchAction) || selectedContainsTranslationBusy}>
                {batchAction === "move" ? "Moving..." : "Move"}
              </button>
              <button type="button" onClick={createFolderFromSelection} disabled={Boolean(batchAction) || selectedContainsTranslationBusy}>
                {batchAction === "create-folder" ? "Creating..." : "New Folder"}
              </button>
              <button type="button" onClick={() => batchTrashVideos(selectedIdsInView)} disabled={Boolean(batchAction) || selectedContainsTranslationBusy}>
                {batchAction === "trash" ? "Removing..." : "Remove"}
              </button>
              <button type="button" onClick={clearSelection} disabled={Boolean(batchAction)}>
                Clear
              </button>
            </div>
          )}

          {pageError && <div className="pageError">{pageError}</div>}
          {pageNotice.message && <div className={`pageNotice ${pageNotice.tone}`} role={pageNotice.tone === "error" ? "alert" : "status"}>
            <span>{pageNotice.message}</span>
            <button
              type="button"
              className="noticeDismiss"
              aria-label="Dismiss notification"
              onClick={() => setPageNotice({ message: "", tone: "info" })}
            >
              ×
            </button>
          </div>}
          {loading && <div className="emptyState">Loading library...</div>}

          {!loading && !pageError && isReviewView && (
            <ReviewView
              videos={reviewVideos}
              deletions={state?.deletions}
              launchingId={launchingId}
              formatDuration={formatDuration}
              formatRelativeTime={formatRelativeTime}
              formatFolderLabel={formatFolderLabel}
              onPlay={play}
              onKeep={toggleKeep}
              onDelete={queueDelete}
            />
          )}

          {!loading && !pageError && !isReviewView && (
            <>
              {!isFavoritesView && filtered.folders.length ? (
                <section className="section folderSection">
                  <div className="sectionHeader">
                    <h2>Folders <span className="sectionCount">{filtered.folders.length}</span></h2>
                  </div>
                  <div className="folderGrid">
                    {filtered.folders.map((folder) => (
                      <FolderTile
                        key={folder.relativePath}
                        folder={folder}
                        removing={removingKey === `folder:${folder.relativePath}`}
                        renaming={renamingKey === `folder:${folder.relativePath}`}
                        error={folderErrors[folder.relativePath]}
                        onOpen={writeHashDir}
                        onRenameFolder={renameFolder}
                        onRemoveFolder={trashFolder}
                      />
                    ))}
                  </div>
                </section>
              ) : null}

              <section className="section">
                <div className="sectionHeader">
                  <h2>{isFavoritesView ? "Favorites" : "Videos"}</h2>
                  <VideoSectionActions
                    itemCount={filtered.videos.length}
                    eligibleCount={eligibleVideoIdsInView.length}
                    allVisibleSelected={allVisibleSelected}
                    batchAction={batchAction}
                    onTranslateEligible={() => batchTranslateVideos(eligibleVideoIdsInView)}
                    onToggleSelectAll={() => selectAllVisible(!allVisibleSelected)}
                  />
                </div>
                {filtered.videos.length ? (
                  <div className={selectedCount > 0 ? "videoGrid selectionMode" : "videoGrid"}>
                    {filtered.videos.map((video) => (
                      <VideoCard
                        key={video.id}
                        video={video}
                        launching={launchingId === video.id}
                        removing={removingKey === `video:${video.id}` || (batchAction === "trash" && selectedVideoIds.has(video.id))}
                        moving={movingKey === `video:${video.id}` || ((batchAction === "move" || batchAction === "create-folder") && selectedVideoIds.has(video.id))}
                        renaming={renamingKey === `video:${video.id}`}
                        translationBusy={isTranslationBusy(video)}
                        selected={selectedVideoIds.has(video.id)}
                        error={cardErrors[video.id]}
                        onPlay={play}
                        onSelectVideo={selectVideo}
                        onToggleFavorite={toggleFavorite}
                        onMoveVideo={moveVideo}
                        onRenameVideo={renameVideo}
                        onRetranslateVideo={(video) => batchTranslateVideos([video.id], { retranslate: true })}
                        onRemoveVideo={queueDelete}
                        onToggleKeep={toggleKeep}
                        reducedMotion={reducedMotion}
                        showLocation={showVideoLocation}
                      />
                    ))}
                  </div>
                ) : (
                  <div className="emptyState">{isFavoritesView ? "No favorites saved yet." : "No videos in this view."}</div>
                )}
              </section>
            </>
          )}
        </div>
      </div>
      {latestUndoableDelete && (
        <div className="undoToast" role="status">
          <span className="undoMessage">
            Moving <strong title={latestUndoableDelete.video.fileName}>{latestUndoableDelete.video.fileName}</strong> to Trash
            {pendingDeletes.length > 1 ? ` (+${pendingDeletes.length - 1} more)` : ""}
          </span>
          <button type="button" onClick={() => undoDelete(latestUndoableDelete.video.id)}>
            Undo <kbd>U</kbd>
          </button>
          <span
            key={latestUndoableDelete.video.id}
            className="undoCountdown"
            style={{ animationDuration: `${Math.max(0, latestUndoableDelete.expiresAt - Date.now())}ms` }}
            aria-hidden="true"
          />
        </div>
      )}
      <MoveDialog
        request={moveRequest}
        destinations={moveDestinations}
        customTargetDir={customMoveTarget}
        busy={batchAction === "move" || Boolean(movingKey) || moveRequestTranslationBusy}
        onChooseDestination={submitMoveDestination}
        onCustomTargetDirChange={setCustomMoveTarget}
        onSubmitCustom={submitCustomMoveDestination}
        onClose={closeMoveDialog}
      />
    </main>
  );
}
