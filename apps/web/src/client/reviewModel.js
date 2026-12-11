export const DECIDE_AFTER_PLAYS = 2;
export const UNDO_DELETE_MS = 5000;

export const REVIEW_MODES = Object.freeze({
  DECIDING: "deciding",
  UNWATCHED: "unwatched",
  KEPT: "kept"
});

const WEEK_MS = 7 * 24 * 3600 * 1000;

export function reviewStage(video) {
  if (video?.keptAt) return REVIEW_MODES.KEPT;
  if (!video?.playCount) return REVIEW_MODES.UNWATCHED;
  return REVIEW_MODES.DECIDING;
}

export function isReadyToDecide(video) {
  return reviewStage(video) === REVIEW_MODES.DECIDING && video.playCount >= DECIDE_AFTER_PLAYS;
}

function timeOf(value) {
  const time = Date.parse(value || "");
  return Number.isFinite(time) ? time : 0;
}

const QUEUE_ORDER = {
  // Most-watched first: those are the ones you have seen enough of to decide.
  [REVIEW_MODES.DECIDING]: (a, b) => (b.playCount - a.playCount)
    || (timeOf(a.lastPlayedAt) - timeOf(b.lastPlayedAt))
    || ((b.size || 0) - (a.size || 0)),
  // Newest arrivals first, matching the daily download flow.
  [REVIEW_MODES.UNWATCHED]: (a, b) => timeOf(b.modifiedTime) - timeOf(a.modifiedTime),
  // Oldest keep decisions first, so space can be reclaimed from long-kept videos.
  [REVIEW_MODES.KEPT]: (a, b) => timeOf(a.keptAt) - timeOf(b.keptAt)
};

export function buildReviewQueue(videos, mode, { excludeIds = new Set() } = {}) {
  const order = QUEUE_ORDER[mode] || QUEUE_ORDER[REVIEW_MODES.DECIDING];
  return (videos || [])
    .filter((video) => video?.id && !excludeIds.has(video.id) && reviewStage(video) === mode)
    .sort(order);
}

export function summarizeLibrary(videos, { now = Date.now() } = {}) {
  const summary = {
    unwatchedCount: 0,
    unwatchedBytes: 0,
    decidingCount: 0,
    decidingBytes: 0,
    readyCount: 0,
    keptCount: 0,
    keptBytes: 0,
    newThisWeekCount: 0
  };
  for (const video of videos || []) {
    const size = video.size || 0;
    const stage = reviewStage(video);
    if (stage === REVIEW_MODES.UNWATCHED) {
      summary.unwatchedCount += 1;
      summary.unwatchedBytes += size;
    } else if (stage === REVIEW_MODES.DECIDING) {
      summary.decidingCount += 1;
      summary.decidingBytes += size;
      if (isReadyToDecide(video)) summary.readyCount += 1;
    } else {
      summary.keptCount += 1;
      summary.keptBytes += size;
    }
    if (now - timeOf(video.modifiedTime) <= WEEK_MS) summary.newThisWeekCount += 1;
  }
  return summary;
}

// Mirrors src/server/format.mjs so client-computed totals match server labels.
export function formatBytes(bytes) {
  const units = ["B", "KB", "MB", "GB", "TB"];
  let value = Number.isFinite(bytes) && bytes > 0 ? bytes : 0;
  let unitIndex = 0;
  while (value >= 1024 && unitIndex < units.length - 1) {
    value /= 1024;
    unitIndex += 1;
  }
  return `${value.toFixed(1)} ${units[unitIndex]}`;
}

export function nextQueueIndex(queue, currentId, previousIndex) {
  if (!queue.length) return -1;
  const index = queue.findIndex((video) => video.id === currentId);
  if (index >= 0) return index;
  return Math.min(Math.max(previousIndex, 0), queue.length - 1);
}
