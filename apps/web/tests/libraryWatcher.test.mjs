import test from "node:test";
import assert from "node:assert/strict";
import { createLibraryWatcher } from "../src/server/libraryWatcher.mjs";

test("library watcher debounces file events into one scan callback", async () => {
  let watchCallback = null;
  let scheduled = null;
  const cleared = [];
  const scans = [];
  const watcher = createLibraryWatcher({
    libraryRoot: "/library",
    debounceMs: 25,
    watch: (_root, _options, callback) => {
      watchCallback = callback;
      return { close() {} };
    },
    setTimer: (callback) => {
      scheduled = callback;
      return "timer";
    },
    clearTimer: (timer) => cleared.push(timer),
    onChange: async (event) => {
      scans.push(event);
    }
  });

  watcher.start();
  watchCallback("rename", "movie-a.mp4");
  watchCallback("rename", "movie-b.mp4");

  assert.deepEqual(cleared, ["timer"]);
  assert.equal(scans.length, 0);

  await scheduled();

  assert.equal(scans.length, 1);
  assert.equal(scans[0].eventType, "rename");
  assert.equal(scans[0].relativePath, "movie-b.mp4");
  assert.equal(watcher.getStatus().lastEventPath, "movie-b.mp4");
});

test("library watcher ignores generated project paths", async () => {
  let watchCallback = null;
  let scheduled = null;
  const scans = [];
  const watcher = createLibraryWatcher({
    libraryRoot: "/library",
    projectRoot: "/library/video-browser",
    watch: (_root, _options, callback) => {
      watchCallback = callback;
      return { close() {} };
    },
    setTimer: (callback) => {
      scheduled = callback;
      return "timer";
    },
    clearTimer: () => {},
    onChange: async (event) => scans.push(event)
  });

  watcher.start();
  watchCallback("change", "video-browser/data/index.json");

  assert.equal(scheduled, null);
  assert.equal(scans.length, 0);
});

test("library watcher ignores library-local MyTube state", () => {
  let watchCallback = null;
  let scheduled = 0;
  const watcher = createLibraryWatcher({
    libraryRoot: "/library",
    projectRoot: "/project",
    watch: (_root, _options, callback) => {
      watchCallback = callback;
      return { close() {} };
    },
    setTimer: () => {
      scheduled += 1;
      return "timer";
    },
    clearTimer: () => {},
    onChange: async () => {}
  });

  watcher.start();
  watchCallback("change", ".mytube/index.json");
  watchCallback("change", ".mytube/user-state.json");
  watchCallback("change", ".mytube/thumbnails/one.jpg");

  assert.equal(scheduled, 0);
});

test("library watcher records asynchronous watcher errors without throwing", () => {
  const listeners = {};
  const watcher = createLibraryWatcher({
    libraryRoot: "/library",
    watch: () => ({
      on(eventName, listener) {
        listeners[eventName] = listener;
      },
      close() {}
    }),
    onChange: async () => {}
  });

  watcher.start();
  listeners.error(new Error("too many open files"));

  assert.equal(watcher.getStatus().enabled, false);
  assert.equal(watcher.getStatus().running, false);
  assert.match(watcher.getStatus().error, /too many open files/);
});
