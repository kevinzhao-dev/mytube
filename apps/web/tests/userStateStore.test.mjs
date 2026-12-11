import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import {
  mergeUserStateIntoVideos,
  readUserState,
  recordDeletions,
  recordPlayback,
  setFavorite,
  setKept,
  summarizeDeletions,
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
        lastPlayedAt: "2026-06-13T00:00:00.000Z",
        keptAt: null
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
    { id: "video-1", fileName: "clip.mp4", favorite: true, playCount: 3, lastPlayedAt: "2026-06-13T00:00:00.000Z", keptAt: null },
    { id: "video-2", fileName: "other.mp4", favorite: false, playCount: 0, lastPlayedAt: null, keptAt: null }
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
    lastPlayedAt: "2026-06-13T01:02:03.000Z",
    keptAt: null
  });
});

test("readUserState never hands out a shared empty state", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const missingPath = path.join(tempRoot, "missing.json");

  const first = await readUserState(missingPath);
  first.videos["video-1"] = { favorite: true };

  assert.deepEqual(await readUserState(missingPath), { videos: {} });
});

test("setKept marks a decision once and clears it without dropping playback", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");
  await recordPlayback(statePath, "video-1", { now: () => new Date("2026-10-01T00:00:00.000Z") });

  await setKept(statePath, "video-1", true, { now: () => new Date("2026-10-02T00:00:00.000Z") });
  const keptAgain = await setKept(statePath, "video-1", true, { now: () => new Date("2026-10-05T00:00:00.000Z") });
  assert.equal(keptAgain.videos["video-1"].keptAt, "2026-10-02T00:00:00.000Z");

  const cleared = await setKept(statePath, "video-1", false);
  assert.equal(cleared.videos["video-1"].keptAt, null);
  assert.equal(cleared.videos["video-1"].playCount, 1);
});

test("recordDeletions keeps anonymous size and play history and drops per-video state", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-user-state-"));
  const statePath = path.join(tempRoot, "user-state.json");
  await recordPlayback(statePath, "video-1");
  await recordPlayback(statePath, "video-1");

  const state = await recordDeletions(statePath, [{ id: "video-1", size: 2048 }, { id: "video-2", size: 1024 }], {
    now: () => new Date("2026-10-10T00:00:00.000Z")
  });

  assert.equal(state.videos["video-1"], undefined);
  assert.deepEqual(state.deletions, [
    { deletedAt: "2026-10-10T00:00:00.000Z", size: 2048, playCount: 2 },
    { deletedAt: "2026-10-10T00:00:00.000Z", size: 1024, playCount: 0 }
  ]);
});

test("summarizeDeletions totals freed space overall and for the recent window", () => {
  const summary = summarizeDeletions([
    { deletedAt: "2026-09-01T00:00:00.000Z", size: 100, playCount: 1 },
    { deletedAt: "2026-10-09T00:00:00.000Z", size: 300, playCount: 3 }
  ], { now: Date.parse("2026-10-11T00:00:00.000Z") });

  assert.deepEqual(summary, { totalCount: 2, totalBytes: 400, recentCount: 1, recentBytes: 300, averagePlays: 2 });
});
