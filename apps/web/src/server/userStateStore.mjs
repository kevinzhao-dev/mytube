import fs from "node:fs/promises";
import path from "node:path";

export const EMPTY_USER_STATE = { videos: {} };

function normalizeVideoState(value = {}) {
  return {
    favorite: Boolean(value.favorite),
    playCount: Number.isFinite(value.playCount) && value.playCount > 0 ? Math.trunc(value.playCount) : 0,
    lastPlayedAt: typeof value.lastPlayedAt === "string" ? value.lastPlayedAt : null
  };
}

function hasUserVideoState(value) {
  return value.favorite || value.playCount > 0 || Boolean(value.lastPlayedAt);
}

function normalizeState(state = EMPTY_USER_STATE) {
  const videos = {};
  for (const [id, value] of Object.entries(state.videos || {})) {
    const normalized = normalizeVideoState(value);
    if (hasUserVideoState(normalized)) videos[id] = normalized;
  }
  return { videos };
}

export async function readUserState(userStatePath = path.resolve("data/user-state.json")) {
  try {
    return normalizeState(JSON.parse(await fs.readFile(userStatePath, "utf8")));
  } catch {
    return EMPTY_USER_STATE;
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
    lastPlayedAt: latestTimestamp(current.lastPlayedAt, existing.lastPlayedAt)
  };
  delete state.videos[oldId];
  state.videos[newId] = next;
  await writeUserState(state, userStatePath);
  return state;
}
