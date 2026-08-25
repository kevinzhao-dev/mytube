import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import {
  mergeUserStateIntoVideos,
  readUserState,
  recordPlayback,
  setFavorite,
  writeUserState
} from "../src/server/userStateStore.mjs";

test("readUserState returns empty state when file is missing or invalid", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const missingPath = path.join(tempRoot, "missing.json");
  const invalidPath = path.join(tempRoot, "invalid.json");
  await fs.writeFile(invalidPath, "{not json");

  assert.deepEqual(await readUserState(missingPath), { videos: {} });
  assert.deepEqual(await readUserState(invalidPath), { videos: {} });
});

test("readUserState ignores empty cleared favorite records", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");
  await fs.writeFile(statePath, JSON.stringify({
    videos: {
      "video-1": { favorite: false, playCount: 0, lastPlayedAt: null }
    }
  }));

  assert.deepEqual(await readUserState(statePath), { videos: {} });
});

test("writeUserState persists state atomically", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "nested", "user-state.json");

  await writeUserState({ videos: { "video-1": { favorite: true, playCount: 2, lastPlayedAt: "2026-06-13T00:00:00.000Z" } } }, statePath);

  assert.deepEqual(await readUserState(statePath), {
    videos: {
      "video-1": {
        favorite: true,
        playCount: 2,
        lastPlayedAt: "2026-06-13T00:00:00.000Z"
      }
    }
  });
});

test("mergeUserStateIntoVideos adds favorite and playback fields", () => {
  const videos = [{ id: "video-1", fileName: "clip.mp4" }, { id: "video-2", fileName: "other.mp4" }];
  const state = {
    videos: {
      "video-1": { favorite: true, playCount: 3, lastPlayedAt: "2026-06-13T00:00:00.000Z" }
    }
  };

  assert.deepEqual(mergeUserStateIntoVideos(videos, state), [
    { id: "video-1", fileName: "clip.mp4", favorite: true, playCount: 3, lastPlayedAt: "2026-06-13T00:00:00.000Z" },
    { id: "video-2", fileName: "other.mp4", favorite: false, playCount: 0, lastPlayedAt: null }
  ]);
});

test("setFavorite updates only favorite state for one video", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");

  const state = await setFavorite(statePath, "video-1", true);

  assert.equal(state.videos["video-1"].favorite, true);
  assert.equal(state.videos["video-1"].playCount, 0);
  assert.equal(state.videos["video-1"].lastPlayedAt, null);
});

test("setFavorite removes empty video state when favorite is cleared", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");
  await setFavorite(statePath, "video-1", true);

  const state = await setFavorite(statePath, "video-1", false);

  assert.deepEqual(state.videos, {});
  assert.deepEqual(await readUserState(statePath), { videos: {} });
});

test("recordPlayback increments play count and updates timestamp", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");
  await setFavorite(statePath, "video-1", true);

  const state = await recordPlayback(statePath, "video-1", { now: () => new Date("2026-06-13T01:02:03.000Z") });

  assert.deepEqual(state.videos["video-1"], {
    favorite: true,
    playCount: 1,
    lastPlayedAt: "2026-06-13T01:02:03.000Z"
  });
});
