import test from "node:test";
import assert from "node:assert/strict";
import { buildFolderView } from "../src/server/indexStore.mjs";

const index = {
  libraryRoot: "/library",
  videos: [
    { id: "root-video", relativePath: "root.mp4", parentDir: ".", fileName: "root.mp4", modifiedTime: "2026-06-10T00:00:00.000Z" },
    { id: "a-video", relativePath: "A/a.mp4", parentDir: "A", fileName: "a.mp4", modifiedTime: "2026-06-11T00:00:00.000Z" },
    { id: "deep-video", relativePath: "A/B/deep.mp4", parentDir: "A/B", fileName: "deep.mp4", modifiedTime: "2026-06-12T00:00:00.000Z" }
  ],
  folders: [
    { relativePath: "A", displayName: "A", parentDir: ".", childFolderCount: 1, childVideoCount: 1 },
    { relativePath: "A/B", displayName: "B", parentDir: "A", childFolderCount: 0, childVideoCount: 1 }
  ]
};

test("buildFolderView returns only direct children for root", () => {
  const view = buildFolderView(index, ".");
  assert.deepEqual(view.folders.map((folder) => folder.relativePath), ["A"]);
  assert.deepEqual(view.videos.map((video) => video.id), ["root-video"]);
});

test("buildFolderView returns only direct children for subfolder", () => {
  const view = buildFolderView(index, "A");
  assert.deepEqual(view.folders.map((folder) => folder.relativePath), ["A/B"]);
  assert.deepEqual(view.videos.map((video) => video.id), ["a-video"]);
});

test("buildFolderView annotates folders with newest descendant video time", () => {
  const rootView = buildFolderView(index, ".");
  const folderA = rootView.folders.find((folder) => folder.relativePath === "A");
  assert.equal(folderA.latestModifiedTime, "2026-06-12T00:00:00.000Z");

  const folderView = buildFolderView(index, "A");
  assert.equal(folderView.folders[0].latestModifiedTime, "2026-06-12T00:00:00.000Z");
});
