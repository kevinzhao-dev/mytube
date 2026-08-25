import test from "node:test";
import assert from "node:assert/strict";
import {
  buildChildFolderPath,
  buildMoveDestinations,
  selectVisibleVideos,
  toggleSelection,
  visibleSelectedIds
} from "../src/client/selectionModel.js";

test("toggleSelection adds and removes video IDs without mutating the input set", () => {
  const selected = new Set(["a"]);
  const withB = toggleSelection(selected, "b", true);
  const withoutA = toggleSelection(withB, "a", false);

  assert.deepEqual([...selected], ["a"]);
  assert.deepEqual([...withB].sort(), ["a", "b"]);
  assert.deepEqual([...withoutA], ["b"]);
});

test("selectVisibleVideos selects the filtered video IDs", () => {
  const videos = [{ id: "a" }, { id: "b" }, { id: "" }, {}];

  assert.deepEqual([...selectVisibleVideos(videos)], ["a", "b"]);
});

test("visibleSelectedIds returns selected IDs that still exist in the visible list", () => {
  const videos = [{ id: "a" }, { id: "b" }, { id: "c" }];
  const selected = new Set(["b", "missing", "a"]);

  assert.deepEqual(visibleSelectedIds(selected, videos), ["a", "b"]);
});

test("buildChildFolderPath creates a child folder path and rejects unsafe names", () => {
  assert.equal(buildChildFolderPath(".", "New Set"), "New Set");
  assert.equal(buildChildFolderPath("Parent", "New Set"), "Parent/New Set");
  assert.equal(buildChildFolderPath("Parent", " ../bad "), "");
  assert.equal(buildChildFolderPath("Parent", "Nested/Bad"), "");
  assert.equal(buildChildFolderPath("Parent", "."), "");
});

test("buildMoveDestinations lists current subfolders before root and other folders", () => {
  const destinations = buildMoveDestinations({
    currentDir: "Parent",
    folders: [
      { displayName: "Child", relativePath: "Parent/Child" }
    ],
    allFolders: [
      { displayName: "Archive", relativePath: "Archive" },
      { displayName: "Child", relativePath: "Parent/Child" },
      { displayName: "Parent", relativePath: "Parent" }
    ]
  });

  assert.deepEqual(destinations.map((destination) => destination.relativePath), ["Parent/Child", ".", "Archive"]);
  assert.equal(destinations[0].group, "Subfolders");
});

test("buildMoveDestinations puts root first when there are no current subfolders", () => {
  const destinations = buildMoveDestinations({
    currentDir: "Parent/Leaf",
    folders: [],
    allFolders: [
      { displayName: "Archive", relativePath: "Archive" },
      { displayName: "Parent", relativePath: "Parent" }
    ]
  });

  assert.deepEqual(destinations.map((destination) => destination.relativePath), [".", "Archive", "Parent"]);
  assert.equal(destinations[0].group, "Common");
});
