import test from "node:test";
import assert from "node:assert/strict";
import { buildRecursiveSearchScope, filterFavoriteVideos, filterVisibleItems } from "../src/client/videoFilters.js";

test("filterFavoriteVideos returns favorited videos sorted by latest modified time by default", () => {
  const videos = [
    { id: "a", fileName: "zeta.mp4", favorite: true, modifiedTime: "2026-06-11T00:00:00.000Z" },
    { id: "b", fileName: "alpha.mp4", favorite: false, modifiedTime: "2026-06-13T00:00:00.000Z" },
    { id: "c", fileName: "beta.mp4", favorite: true, modifiedTime: "2026-06-12T00:00:00.000Z" }
  ];

  assert.deepEqual(filterFavoriteVideos(videos).map((video) => video.id), ["c", "a"]);
});

test("filterFavoriteVideos can sort favorited videos by name", () => {
  const videos = [
    { id: "a", fileName: "zeta.mp4", favorite: true, modifiedTime: "2026-06-12T00:00:00.000Z" },
    { id: "b", fileName: "alpha.mp4", favorite: true, modifiedTime: "2026-06-11T00:00:00.000Z" }
  ];

  assert.deepEqual(filterFavoriteVideos(videos, { sortOrder: "name" }).map((video) => video.id), ["b", "a"]);
});

test("filterVisibleItems filters folders and videos by query", () => {
  const folders = [{ displayName: "Movies" }, { displayName: "Shows" }];
  const videos = [{ fileName: "travel.mp4" }, { fileName: "music.mp4" }];

  assert.deepEqual(filterVisibleItems({ folders, videos, query: "mo" }), {
    folders: [{ displayName: "Movies" }],
    videos: []
  });
});

test("filterVisibleItems sorts folders and videos by latest modified time", () => {
  const folders = [
    { displayName: "Older", latestModifiedTime: "2026-06-10T00:00:00.000Z" },
    { displayName: "Newer", latestModifiedTime: "2026-06-12T00:00:00.000Z" }
  ];
  const videos = [
    { id: "old", fileName: "old.mp4", modifiedTime: "2026-06-09T00:00:00.000Z" },
    { id: "new", fileName: "new.mp4", modifiedTime: "2026-06-13T00:00:00.000Z" }
  ];

  const filtered = filterVisibleItems({ folders, videos, sortOrder: "latest" });

  assert.deepEqual(filtered.folders.map((folder) => folder.displayName), ["Newer", "Older"]);
  assert.deepEqual(filtered.videos.map((video) => video.id), ["new", "old"]);
});

test("filterVisibleItems sorts folders and videos by name", () => {
  const folders = [
    { displayName: "Zeta", latestModifiedTime: "2026-06-12T00:00:00.000Z" },
    { displayName: "Alpha", latestModifiedTime: "2026-06-10T00:00:00.000Z" }
  ];
  const videos = [
    { id: "z", fileName: "zeta.mp4", modifiedTime: "2026-06-13T00:00:00.000Z" },
    { id: "a", fileName: "alpha.mp4", modifiedTime: "2026-06-09T00:00:00.000Z" }
  ];

  const filtered = filterVisibleItems({ folders, videos, sortOrder: "name" });

  assert.deepEqual(filtered.folders.map((folder) => folder.displayName), ["Alpha", "Zeta"]);
  assert.deepEqual(filtered.videos.map((video) => video.id), ["a", "z"]);
});

test("buildRecursiveSearchScope includes descendants of the current folder", () => {
  const folders = [
    { relativePath: "Current", displayName: "Current", parentDir: "." },
    { relativePath: "Current/Nested", displayName: "Nested", parentDir: "Current" },
    { relativePath: "Other", displayName: "Other", parentDir: "." }
  ];
  const videos = [
    { id: "direct", fileName: "direct.mp4", parentDir: "Current" },
    { id: "nested", fileName: "nested.mp4", parentDir: "Current/Nested" },
    { id: "other", fileName: "other.mp4", parentDir: "Other" }
  ];

  const scope = buildRecursiveSearchScope({ currentDir: "Current", folders, videos });

  assert.deepEqual(scope.folders.map((folder) => folder.relativePath), ["Current/Nested"]);
  assert.deepEqual(scope.videos.map((video) => video.id), ["direct", "nested"]);
});
