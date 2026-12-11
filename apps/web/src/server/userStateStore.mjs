import fs from "node:fs/promises";
import path from "node:path";

export const EMPTY_USER_STATE = Object.freeze({ videos: Object.freeze({}) });

// Deletion history only feeds aggregate stats, so it keeps no paths and is capped.
const MAX_DELETION_RECORDS = 5000;

function normalizeVideoState(value = {}) {
  return {
    favorite: Boolean(value.favorite),
    playCount: Number.isFinite(value.playCount) && value.playCount > 0 ? Math.trunc(value.playCount) : 0,
    lastPlayedAt: typeof value.lastPlayedAt === "string" ? value.lastPlayedAt : null,
    keptAt: typeof value.keptAt === "string" ? value.keptAt : null
  };
}

function hasUserVideoState(value) {
  return value.favorite || value.playCount > 0 || Boolean(value.lastPlayedAt) || Boolean(value.keptAt);
}

function normalizeDeletion(value = {}) {
  if (typeof value.deletedAt !== "string" || !Number.isFinite(Date.parse(value.deletedAt))) return null;
  return {
    deletedAt: value.deletedAt,
    size: Number.isFinite(value.size) && value.size > 0 ? Math.trunc(value.size) : 0,
    playCount: Number.isFinite(value.playCount) && value.playCount > 0 ? Math.trunc(value.playCount) : 0
  };
}

function normalizeState(state = EMPTY_USER_STATE) {
  const videos = {};
  for (const [id, value] of Object.entries(state.videos || {})) {
    const normalized = normalizeVideoState(value);
    if (hasUserVideoState(normalized)) videos[id] = normalized;
  }
  const deletions = (Array.isArray(state.deletions) ? state.deletions : [])
    .map(normalizeDeletion)
    .filter(Boolean)
    .slice(-MAX_DELETION_RECORDS);
  return deletions.length ? { videos, deletions } : { videos };
}

export async function readUserState(userStatePath = path.resolve("data/user-state.json")) {
  try {
    return normalizeState(JSON.parse(await fs.readFile(userStatePath, "utf8")));
  } catch {
    return normalizeState(EMPTY_USER_STATE);
  }
}

export async function writeUserState(state, userStatePath = path.resolve("data/user-state.json")) {
  await fs.mkdir(path.dirname(userStatePath), { recursive: true });
  const tempPath = `${userStatePath}.tmp`;
  await fs.writeFile(tempPath, JSON.stringify(normalizeState(state), null, 2));
  await fs.rename(tempPath, userStatePath);
}

export function mergeUserStateIntoVideos(videos, state = EMPTY_USER_STATE) {
  const normalized = normalizeState(state);
  return videos.map((video) => ({
    ...video,
    ...normalizeVideoState(normalized.videos[video.id])
  }));
}

export async function setFavorite(userStatePath, id, favorite) {
  const state = await readUserState(userStatePath);
  const next = {
    ...normalizeVideoState(state.videos[id]),
    favorite: Boolean(favorite)
  };
  if (!hasUserVideoState(next)) {
    delete state.videos[id];
  } else {
    state.videos[id] = next;
  }
  await writeUserState(state, userStatePath);
  return state;
}

export async function setKept(userStatePath, id, kept, { now = () => new Date() } = {}) {
  const state = await readUserState(userStatePath);
  const current = normalizeVideoState(state.videos[id]);
  const next = { ...current, keptAt: kept ? current.keptAt || now().toISOString() : null };
  if (!hasUserVideoState(next)) {
    delete state.videos[id];
  } else {
    state.videos[id] = next;
  }
  await writeUserState(state, userStatePath);
  return state;
}

export async function recordDeletions(userStatePath, videos, { now = () => new Date() } = {}) {
  if (!videos?.length) return readUserState(userStatePath);
  const state = await readUserState(userStatePath);
  const deletedAt = now().toISOString();
  const deletions = [...(state.deletions || [])];
  for (const video of videos) {
    const current = normalizeVideoState(state.videos[video.id]);
    deletions.push({ deletedAt, size: video.size, playCount: current.playCount });
    delete state.videos[video.id];
  }
  state.deletions = deletions;
  await writeUserState(state, userStatePath);
  return readUserState(userStatePath);
}

export function summarizeDeletions(deletions = [], { now = Date.now(), windowDays = 7 } = {}) {
  const windowStart = now - windowDays * 24 * 3600 * 1000;
  let totalBytes = 0;
  let recentCount = 0;
  let recentBytes = 0;
  let totalPlays = 0;
  for (const deletion of deletions) {
    totalBytes += deletion.size;
    totalPlays += deletion.playCount;
    if (Date.parse(deletion.deletedAt) >= windowStart) {
      recentCount += 1;
      recentBytes += deletion.size;
    }
  }
  return {
    totalCount: deletions.length,
    totalBytes,
    recentCount,
    recentBytes,
    averagePlays: deletions.length ? totalPlays / deletions.length : 0
  };
}

export async function recordPlayback(userStatePath, id, { now = () => new Date() } = {}) {
  const state = await readUserState(userStatePath);
  const current = normalizeVideoState(state.videos[id]);
  state.videos[id] = {
    ...current,
    playCount: current.playCount + 1,
    lastPlayedAt: now().toISOString()
  };
  await writeUserState(state, userStatePath);
  return state;
}

function latestTimestamp(first, second) {
  if (!first) return second || null;
  if (!second) return first;
  return Date.parse(first) >= Date.parse(second) ? first : second;
}

export async function moveVideoState(userStatePath, oldId, newId) {
  if (!oldId || !newId || oldId === newId) return readUserState(userStatePath);
  const state = await readUserState(userStatePath);
  const current = normalizeVideoState(state.videos[oldId]);
  if (!hasUserVideoState(current)) return state;

  const existing = normalizeVideoState(state.videos[newId]);
  const next = {
    favorite: current.favorite || existing.favorite,
    playCount: Math.max(current.playCount, existing.playCount),
    lastPlayedAt: latestTimestamp(current.lastPlayedAt, existing.lastPlayedAt),
    keptAt: current.keptAt || existing.keptAt
  };
  delete state.videos[oldId];
  state.videos[newId] = next;
  await writeUserState(state, userStatePath);
  return state;
}
