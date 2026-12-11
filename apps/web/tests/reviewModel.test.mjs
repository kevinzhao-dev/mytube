import test from "node:test";
import assert from "node:assert/strict";
import {
  REVIEW_MODES,
  buildReviewQueue,
  isReadyToDecide,
  nextQueueIndex,
  reviewStage,
  summarizeLibrary
} from "../src/client/reviewModel.js";

const now = Date.parse("2026-10-11T12:00:00Z");
const videos = [
  { id: "new-old", playCount: 0, size: 100, modifiedTime: "2026-09-01T00:00:00Z" },
  { id: "new-fresh", playCount: 0, size: 200, modifiedTime: "2026-10-10T00:00:00Z" },
  { id: "once", playCount: 1, size: 300, modifiedTime: "2026-10-01T00:00:00Z", lastPlayedAt: "2026-10-05T00:00:00Z" },
  { id: "thrice", playCount: 3, size: 400, modifiedTime: "2026-10-02T00:00:00Z", lastPlayedAt: "2026-10-09T00:00:00Z" },
  { id: "kept", playCount: 2, size: 500, modifiedTime: "2026-08-01T00:00:00Z", keptAt: "2026-09-01T00:00:00Z" }
];

test("review stages separate unwatched, deciding, and kept videos", () => {
  assert.deepEqual(videos.map(reviewStage), [
    REVIEW_MODES.UNWATCHED,
    REVIEW_MODES.UNWATCHED,
    REVIEW_MODES.DECIDING,
    REVIEW_MODES.DECIDING,
    REVIEW_MODES.KEPT
  ]);
  assert.equal(isReadyToDecide(videos[2]), false);
  assert.equal(isReadyToDecide(videos[3]), true);
  assert.equal(isReadyToDecide(videos[4]), false);
});

test("review queues put the most actionable video first and skip pending deletes", () => {
  assert.deepEqual(buildReviewQueue(videos, REVIEW_MODES.DECIDING).map((video) => video.id), ["thrice", "once"]);
  assert.deepEqual(buildReviewQueue(videos, REVIEW_MODES.UNWATCHED).map((video) => video.id), ["new-fresh", "new-old"]);
  assert.deepEqual(
    buildReviewQueue(videos, REVIEW_MODES.UNWATCHED, { excludeIds: new Set(["new-fresh"]) }).map((video) => video.id),
    ["new-old"]
  );
});

test("library summary counts decisions, space, and this week's arrivals", () => {
  assert.deepEqual(summarizeLibrary(videos, { now }), {
    unwatchedCount: 2,
    unwatchedBytes: 300,
    decidingCount: 2,
    decidingBytes: 700,
    readyCount: 1,
    keptCount: 1,
    keptBytes: 500,
    newThisWeekCount: 1
  });
});

test("after a decision the queue advances to the video that took its place", () => {
  const queue = [{ id: "b" }, { id: "c" }];
  assert.equal(nextQueueIndex(queue, "a", 0), 0);
  assert.equal(nextQueueIndex(queue, "c", 0), 1);
  assert.equal(nextQueueIndex(queue, "gone", 5), 1);
  assert.equal(nextQueueIndex([], "a", 0), -1);
});
