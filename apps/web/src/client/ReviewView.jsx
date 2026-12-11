import { useEffect, useMemo, useRef, useState } from "react";
import {
  DECIDE_AFTER_PLAYS,
  REVIEW_MODES,
  buildReviewQueue,
  formatBytes,
  isReadyToDecide,
  nextQueueIndex,
  summarizeLibrary
} from "./reviewModel.js";
import { isTranslationBusy } from "./translationModel.js";

const MODE_TABS = [
  { mode: REVIEW_MODES.DECIDING, label: "Deciding" },
  { mode: REVIEW_MODES.UNWATCHED, label: "Unwatched" },
  { mode: REVIEW_MODES.KEPT, label: "Kept" }
];

const EMPTY_MESSAGES = {
  [REVIEW_MODES.DECIDING]: "Nothing waiting for a decision. Videos land here after you play them.",
  [REVIEW_MODES.UNWATCHED]: "No unwatched videos. New downloads show up here automatically.",
  [REVIEW_MODES.KEPT]: "No kept videos yet. Press K while reviewing to keep one."
};

const QUEUE_PREVIEW_LENGTH = 14;

function isTypingTarget(target) {
  return target instanceof HTMLElement
    && (target.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName));
}

function StatTile({ label, value, detail, tone = "" }) {
  return (
    <div className={tone ? `reviewStat ${tone}` : "reviewStat"}>
      <span className="reviewStatLabel">{label}</span>
      <strong>{value}</strong>
      {detail && <span className="reviewStatDetail">{detail}</span>}
    </div>
  );
}

function Shortcut({ keys }) {
  return <kbd>{keys}</kbd>;
}

export function ReviewView({
  videos,
  deletions,
  launchingId,
  formatDuration,
  formatRelativeTime,
  formatFolderLabel,
  onPlay,
  onKeep,
  onDelete
}) {
  const [mode, setMode] = useState(REVIEW_MODES.DECIDING);
  const [currentId, setCurrentId] = useState("");
  const previousIndexRef = useRef(0);
  const summary = useMemo(() => summarizeLibrary(videos), [videos]);
  const queue = useMemo(() => buildReviewQueue(videos, mode), [mode, videos]);
  const currentIndex = nextQueueIndex(queue, currentId, previousIndexRef.current);
  const current = currentIndex >= 0 ? queue[currentIndex] : null;
  const deletionBlocked = current ? isTranslationBusy(current) : false;

  useEffect(() => {
    previousIndexRef.current = Math.max(currentIndex, 0);
    if (current && current.id !== currentId) setCurrentId(current.id);
  }, [current, currentId, currentIndex]);

  function switchMode(nextMode) {
    setMode(nextMode);
    setCurrentId("");
    previousIndexRef.current = 0;
  }

  function step(offset) {
    if (!queue.length) return;
    const nextIndex = Math.min(Math.max(currentIndex + offset, 0), queue.length - 1);
    setCurrentId(queue[nextIndex].id);
  }

  const actionsRef = useRef({});
  actionsRef.current = {
    play: () => current && onPlay(current.id),
    keep: () => current && onKeep(current, mode !== REVIEW_MODES.KEPT),
    remove: () => current && !deletionBlocked && onDelete(current),
    next: () => step(1),
    previous: () => step(-1)
  };

  useEffect(() => {
    const onKeyDown = (event) => {
      if (event.metaKey || event.ctrlKey || event.altKey || isTypingTarget(event.target)) return;
      const actions = actionsRef.current;
      const handlers = {
        Enter: actions.play,
        p: actions.play,
        k: actions.keep,
        d: actions.remove,
        Delete: actions.remove,
        Backspace: actions.remove,
        ArrowRight: actions.next,
        j: actions.next,
        ArrowLeft: actions.previous
      };
      const handler = handlers[event.key];
      if (!handler) return;
      event.preventDefault();
      handler();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, []);

  const counts = {
    [REVIEW_MODES.DECIDING]: summary.decidingCount,
    [REVIEW_MODES.UNWATCHED]: summary.unwatchedCount,
    [REVIEW_MODES.KEPT]: summary.keptCount
  };
  const upcoming = queue.slice(currentIndex, currentIndex + QUEUE_PREVIEW_LENGTH);
  const snapshots = (current?.snapshots || []).filter(Boolean);
  const readyToDecide = current ? isReadyToDecide(current) : false;
  const keepLabel = mode === REVIEW_MODES.KEPT ? "Unkeep" : "Keep";

  return (
    <section className="reviewView" aria-label="Review">
      <div className="reviewStats">
        <StatTile
          label="Ready to decide"
          value={summary.readyCount}
          detail={`played ${DECIDE_AFTER_PLAYS}+ times`}
          tone={summary.readyCount ? "attention" : ""}
        />
        <StatTile label="Unwatched" value={summary.unwatchedCount} detail={formatBytes(summary.unwatchedBytes)} />
        <StatTile label="New this week" value={summary.newThisWeekCount} />
        <StatTile
          label="Deleted this week"
          value={deletions?.recentCount || 0}
          detail={`${deletions?.recentLabel || "0.0 B"} freed`}
        />
        <StatTile
          label="Freed overall"
          value={deletions?.totalLabel || "0.0 B"}
          detail={deletions?.totalCount
            ? `${deletions.totalCount} videos · avg ${deletions.averagePlays.toFixed(1)} plays`
            : "nothing deleted yet"}
          tone="good"
        />
      </div>

      <div className="reviewTabs" role="tablist" aria-label="Review queue">
        {MODE_TABS.map((tab) => (
          <button
            key={tab.mode}
            type="button"
            role="tab"
            aria-selected={mode === tab.mode ? "true" : "false"}
            className={mode === tab.mode ? "active" : ""}
            onClick={() => switchMode(tab.mode)}
          >
            {tab.label}
            <span className="reviewTabCount">{counts[tab.mode]}</span>
          </button>
        ))}
      </div>

      {current ? (
        <>
          <div className="reviewStage">
            <div className="reviewShots">
              {snapshots.length ? snapshots.map((snapshot, index) => (
                <div className="reviewShot" key={snapshot}>
                  <img src={snapshot} alt={`Frame ${index + 1} of ${current.fileName}`} />
                </div>
              )) : <div className="reviewShot empty">No preview frames</div>}
            </div>

            <aside className="reviewDetails">
              <span className="reviewPosition">{currentIndex + 1} of {queue.length}</span>
              <h2 title={current.fileName}>{current.fileName}</h2>
              {readyToDecide && (
                <span className="stageTag decide">Played {current.playCount} times · time to decide</span>
              )}
              <dl className="reviewFacts">
                <dt>Size</dt>
                <dd>{current.sizeLabel}</dd>
                {formatDuration(current.duration) && (
                  <>
                    <dt>Length</dt>
                    <dd>{formatDuration(current.duration)}</dd>
                  </>
                )}
                <dt>Plays</dt>
                <dd>{current.playCount || 0}</dd>
                <dt>Last watched</dt>
                <dd>{current.lastPlayedAt ? formatRelativeTime(current.lastPlayedAt) : "Never"}</dd>
                <dt>Added</dt>
                <dd>{formatRelativeTime(current.modifiedTime)}</dd>
                <dt>Folder</dt>
                <dd>{formatFolderLabel(current.parentDir)}</dd>
              </dl>

              <div className="reviewActions">
                <button type="button" className="reviewDelete" onClick={actionsRef.current.remove} disabled={deletionBlocked}>
                  <span>Delete</span><Shortcut keys="D" />
                </button>
                <button type="button" className="reviewKeep" onClick={actionsRef.current.keep}>
                  <span>{keepLabel}</span><Shortcut keys="K" />
                </button>
                <button type="button" onClick={actionsRef.current.play} disabled={launchingId === current.id}>
                  <span>{launchingId === current.id ? "Opening..." : "Play"}</span><Shortcut keys="↵" />
                </button>
                <button type="button" onClick={actionsRef.current.next} disabled={currentIndex >= queue.length - 1}>
                  <span>Skip</span><Shortcut keys="→" />
                </button>
              </div>
              {deletionBlocked && (
                <p className="reviewHint">Translation is running for this video. Delete is available once it finishes.</p>
              )}
            </aside>
          </div>

          <div className="reviewQueue" aria-label="Up next">
            {upcoming.map((video) => (
              <button
                key={video.id}
                type="button"
                className={video.id === current.id ? "reviewQueueItem active" : "reviewQueueItem"}
                onClick={() => setCurrentId(video.id)}
              >
                <span className="reviewQueueThumb">
                  {video.snapshots?.[0] && <img src={video.snapshots[0]} alt="" loading="lazy" />}
                </span>
                <span className="reviewQueueName" title={video.fileName}>{video.fileName}</span>
                <span className="reviewQueueMeta">
                  {video.sizeLabel}{video.playCount ? ` · ${video.playCount}×` : ""}
                </span>
              </button>
            ))}
          </div>
        </>
      ) : (
        <div className="emptyState">{EMPTY_MESSAGES[mode]}</div>
      )}
    </section>
  );
}
