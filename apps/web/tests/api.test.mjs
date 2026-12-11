import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { createApp, createBatchCreateFolderHandler, createBatchMoveHandler, createBatchTrashHandler, createEventsHandler, createFavoriteHandler, createKeepHandler, createMoveHandler, createPlayHandler, createRenameHandler, createStateHandler, createTrashHandler, movePathToTrash } from "../src/server/app.mjs";
import { createScanEventBroker } from "../src/server/scanEvents.mjs";
import { stableVideoId } from "../src/server/scanner.mjs";
import { createBatchTranslateHandler } from "../src/server/translationApi.mjs";
import { readUserState } from "../src/server/userStateStore.mjs";

function jsonResponse() {
  return {
    statusCode: 200,
    body: null,
    status(code) {
      this.statusCode = code;
      return this;
    },
    json(payload) {
      this.body = payload;
      return this;
    }
  };
}

async function listen(app) {
  return await new Promise((resolve, reject) => {
    const server = app.listen(0, "127.0.0.1", () => {
      const address = server.address();
      resolve({ server, baseUrl: `http://127.0.0.1:${address.port}` });
    });
    server.on("error", reject);
  });
}

async function request(url, { headers = {} } = {}) {
  return await new Promise((resolve, reject) => {
    const outgoing = http.request(url, { headers }, (incoming) => {
      let body = "";
      incoming.setEncoding("utf8");
      incoming.on("data", (chunk) => { body += chunk; });
      incoming.on("end", () => resolve({ status: incoming.statusCode, body }));
    });
    outgoing.on("error", reject);
    outgoing.end();
  });
}

test("app serves an explicit installed static directory", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-static-"));
  const distDir = path.join(tempRoot, "web");
  const indexPath = path.join(tempRoot, "index.json");
  await fs.mkdir(distDir);
  await fs.writeFile(path.join(distDir, "index.html"), "<html>installed</html>");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    thumbnailDir: path.join(tempRoot, "thumbs"),
    distDir,
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: async () => {},
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  const response = await fetch(`${baseUrl}/`);
  assert.equal(response.status, 200);
  assert.equal(await response.text(), "<html>installed</html>");
});

test("health echoes the launch-specific readiness nonce", async (t) => {
  const app = createApp({
    startWatcher: false,
    launchNonce: "expected-launch-nonce",
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: async () => {},
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  const response = await fetch(`${baseUrl}/api/health`);
  assert.equal(response.status, 200);
  assert.deepEqual(await response.json(), { ok: true, launchNonce: "expected-launch-nonce" });
});

test("app rejects non-loopback Host and Origin headers", async (t) => {
  const app = createApp({
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: async () => {},
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());
  const authority = new URL(baseUrl).host;

  const rebindingHost = await request(`${baseUrl}/api/health`, {
    headers: { Host: "attacker.example" }
  });
  const crossOrigin = await request(`${baseUrl}/api/health`, {
    headers: { Host: authority, Origin: "https://attacker.example" }
  });
  const loopbackOrigin = await request(`${baseUrl}/api/health`, {
    headers: { Host: authority, Origin: baseUrl }
  });

  assert.equal(rebindingHost.status, 403);
  assert.equal(crossOrigin.status, 403);
  assert.equal(loopbackOrigin.status, 200);
});

test("app owns one injected translation manager and exposes the batch route", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-translation-app-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{
      id: "video-1",
      absolutePath: videoPath,
      relativePath: "clip.mp4",
      parentDir: ".",
      fileName: "clip.mp4",
      translationEligible: true,
      hasSubtitle: false
    }],
    folders: []
  }));
  let factoryCount = 0;
  let startCount = 0;
  let closeCount = 0;
  const submitted = [];
  const createTranslationManagerFn = (options) => {
    factoryCount += 1;
    assert.equal(typeof options.eventBroker.publish, "function");
    return {
      start: async () => { startCount += 1; },
      close: async () => { closeCount += 1; },
      submitPaths: async (paths) => {
        submitted.push(...paths);
        return { queuedPaths: paths, duplicatePaths: [], failures: [] };
      },
      decorateVideos: (videos) => videos.map((video) => ({ ...video, translationStatus: "queued" })),
      isBusyPath: () => false
    };
  };
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    thumbnailDir: path.join(tempRoot, "thumbs"),
    distDir: path.join(tempRoot, "missing-dist"),
    translatorCommand: "/fake/video-translator",
    translatorRunner: "/fake/run.sh",
    translationWorkspaceRoot: "/fake/workspace",
    startWatcher: false,
    createTranslationManagerFn
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  await app.locals.translationStartup;
  const response = await fetch(`${baseUrl}/api/batch/translate`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ ids: ["video-1"] })
  });

  assert.equal(response.status, 200);
  assert.deepEqual((await response.json()).queued, ["video-1"]);
  assert.deepEqual(submitted, [videoPath]);
  assert.equal(factoryCount, 1);
  assert.equal(startCount, 1);
  await app.locals.closeResources();
  assert.equal(closeCount, 1);
});

test("translation-dependent requests wait for manager startup without caller coordination", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-startup-wait-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  let resolveStartup;
  const startup = new Promise((resolve) => { resolveStartup = resolve; });
  t.after(() => resolveStartup());
  let submitCount = 0;
  let markSubmitEntered;
  const submitEntered = new Promise((resolve) => { markSubmitEntered = resolve; });
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: () => startup,
      close: async () => {},
      submitPaths: async (paths) => {
        submitCount += 1;
        markSubmitEntered();
        return { queuedPaths: paths, duplicatePaths: [], failures: [] };
      },
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  let settled = false;
  const responsePromise = fetch(`${baseUrl}/api/batch/translate`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ ids: ["video-1"] })
  }).then((response) => {
    settled = true;
    return response;
  });
  const beforeStartup = await Promise.race([
    submitEntered.then(() => "submitted"),
    new Promise((resolve) => setTimeout(() => resolve("blocked"), 100))
  ]);

  assert.equal(beforeStartup, "blocked");
  assert.equal(settled, false);
  assert.equal(submitCount, 0);

  resolveStartup();
  const response = await responsePromise;
  assert.equal(response.status, 200);
  assert.equal(submitCount, 1);
});

test("translation-dependent routes fail closed when manager startup rejects", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-startup-failure-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const targetDir = path.join(tempRoot, "Target");
  await fs.mkdir(targetDir);
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  let submitCount = 0;
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => { throw new Error("queue status unavailable"); },
      close: async () => {},
      submitPaths: async () => { submitCount += 1; },
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  const requests = [
    fetch(`${baseUrl}/api/state`),
    fetch(`${baseUrl}/api/batch/translate`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ ids: ["video-1"] })
    }),
    fetch(`${baseUrl}/api/move`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ type: "video", id: "video-1", targetDir: "Target" })
    })
  ];
  const responses = await Promise.all(requests);

  assert.deepEqual(responses.map((response) => response.status), [503, 503, 503]);
  for (const response of responses) {
    assert.match((await response.json()).error, /Translation service is unavailable.*queue status unavailable/);
  }
  assert.equal(submitCount, 0);
  assert.equal(await fs.readFile(videoPath, "utf8"), "video");
  await assert.rejects(() => fs.access(path.join(targetDir, "clip.mp4")), /ENOENT/);
  const health = await fetch(`${baseUrl}/api/health`);
  assert.equal(health.status, 200);
});

test("a queue submission reserves its exact path until a competing move observes busy state", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-queue-move-race-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const targetDir = path.join(tempRoot, "Target");
  await fs.mkdir(targetDir);
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  let busy = false;
  let markBusyCheck;
  const busyChecked = new Promise((resolve) => { markBusyCheck = resolve; });
  let releaseSubmission;
  const submissionBlocked = new Promise((resolve) => { releaseSubmission = resolve; });
  t.after(() => releaseSubmission());
  let markSubmissionEntered;
  const submissionEntered = new Promise((resolve) => { markSubmissionEntered = resolve; });
  let submittedOptions;
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    thumbnailDir: path.join(tempRoot, "thumbs"),
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: async () => {},
      submitPaths: async (paths, options) => {
        submittedOptions = options;
        markSubmissionEntered();
        await submissionBlocked;
        busy = true;
        return { queuedPaths: paths, duplicatePaths: [], failures: [] };
      },
      decorateVideos: (videos) => videos,
      isBusyPath: (candidate) => {
        if (candidate === videoPath) markBusyCheck();
        return busy && candidate === videoPath;
      }
    })
  });
  const { server, baseUrl } = await listen(app);
  t.after(() => server.close());

  const translateResponse = fetch(`${baseUrl}/api/batch/translate`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ ids: ["video-1"] })
  });
  await submissionEntered;
  let moveSettled = false;
  const moveResponse = fetch(`${baseUrl}/api/move`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ type: "video", id: "video-1", targetDir: "Target" })
  }).then((response) => {
    moveSettled = true;
    return response;
  });
  const beforeSubmission = await Promise.race([
    busyChecked.then(() => "checked"),
    new Promise((resolve) => setTimeout(() => resolve("blocked"), 100))
  ]);

  assert.equal(beforeSubmission, "blocked");
  assert.equal(moveSettled, false);

  releaseSubmission();
  const [translated, moved] = await Promise.all([translateResponse, moveResponse]);
  assert.equal(translated.status, 200);
  assert.equal(moved.status, 409);
  assert.match((await moved.json()).error, /Translation is queued or running/);
  assert.equal(await fs.readFile(videoPath, "utf8"), "video");
  assert.equal(submittedOptions.containmentContracts[0].policy, "canonical-v1");
  assert.equal(submittedOptions.containmentContracts[0].logicalInputPath, videoPath);
  await assert.rejects(() => fs.access(path.join(targetDir, "clip.mp4")), /ENOENT/);
});

test("recursive folder reservations conflict with exact descendant reservations", async () => {
  const appModule = await import("../src/server/app.mjs");
  assert.equal(typeof appModule.createPathOperationCoordinator, "function");
  const coordinator = appModule.createPathOperationCoordinator();
  let releaseFolder;
  const folderBlocked = new Promise((resolve) => { releaseFolder = resolve; });
  let markFolderEntered;
  const folderEntered = new Promise((resolve) => { markFolderEntered = resolve; });
  const folderOperation = coordinator.run(
    [{ path: "/library/Series", recursive: true }],
    async () => {
      markFolderEntered();
      await folderBlocked;
    }
  );
  await folderEntered;
  let exactStarted = false;
  const exactOperation = coordinator.run(
    [{ path: "/library/Series/clip.mp4", recursive: false }],
    async () => { exactStarted = true; }
  );
  await new Promise((resolve) => setImmediate(resolve));

  assert.equal(exactStarted, false);

  releaseFolder();
  await Promise.all([folderOperation, exactOperation]);
  assert.equal(exactStarted, true);
});

test("folder rename completion prevents a waiting translation from queuing its stale indexed path", async () => {
  const { createPathOperationCoordinator } = await import("../src/server/app.mjs");
  assert.equal(typeof createPathOperationCoordinator, "function");
  const coordinator = createPathOperationCoordinator();
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-folder-queue-race-"));
  const indexPath = path.join(libraryRoot, "index.json");
  const folderPath = path.join(libraryRoot, "Series");
  const videoPath = path.join(folderPath, "clip.mp4");
  await fs.mkdir(folderPath);
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "old-id", absolutePath: videoPath, relativePath: "Series/clip.mp4", parentDir: "Series", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Series", displayName: "Series", parentDir: ".", childFolderCount: 0, childVideoCount: 1 }]
  }));
  let releaseScan;
  const scanBlocked = new Promise((resolve) => { releaseScan = resolve; });
  let markScanEntered;
  const scanEntered = new Promise((resolve) => { markScanEntered = resolve; });
  const renameHandler = createRenameHandler({
    libraryRoot,
    indexPath,
    withPathReservations: (reservations, operation) => coordinator.run(reservations, operation),
    isBusyPath: () => false,
    runScan: async () => {
      markScanEntered();
      await scanBlocked;
      const nextPath = path.join(libraryRoot, "Shows", "clip.mp4");
      await fs.writeFile(indexPath, JSON.stringify({
        libraryRoot,
        scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
        videos: [{ id: "new-id", absolutePath: nextPath, relativePath: "Shows/clip.mp4", parentDir: "Shows", fileName: "clip.mp4" }],
        folders: [{ relativePath: "Shows", displayName: "Shows", parentDir: ".", childFolderCount: 0, childVideoCount: 1 }]
      }));
      return { scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const submitted = [];
  let readCount = 0;
  let markInitialRead;
  const initialRead = new Promise((resolve) => { markInitialRead = resolve; });
  const translateHandler = createBatchTranslateHandler({
    libraryRoot,
    indexPath,
    withPathReservations: (reservations, operation) => coordinator.run(reservations, operation),
    readIndexFn: async (targetPath) => {
      const index = JSON.parse(await fs.readFile(targetPath, "utf8"));
      readCount += 1;
      if (readCount === 1) markInitialRead();
      return index;
    },
    submitPaths: async (paths) => {
      submitted.push(...paths);
      return { queuedPaths: paths, duplicatePaths: [], failures: [] };
    }
  });
  const renameResponse = jsonResponse();
  const translateResponse = jsonResponse();

  const renamePromise = renameHandler({ body: { type: "folder", relativePath: "Series", newName: "Shows" } }, renameResponse);
  await scanEntered;
  let translateSettled = false;
  const translatePromise = translateHandler({ body: { ids: ["old-id"] } }, translateResponse).then(() => {
    translateSettled = true;
  });
  await initialRead;
  await new Promise((resolve) => setImmediate(resolve));

  assert.equal(translateSettled, false);
  assert.deepEqual(submitted, []);

  releaseScan();
  await Promise.all([renamePromise, translatePromise]);
  assert.equal(renameResponse.statusCode, 200);
  assert.equal(translateResponse.statusCode, 404);
  assert.deepEqual(translateResponse.body.missingIds, ["old-id"]);
  assert.deepEqual(submitted, []);
});

test("state handler returns the current folder view", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: path.join(tempRoot, "clip.mp4"), relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4", translationEligible: true, hasSubtitle: false }],
    folders: [
      { relativePath: "Archive", displayName: "Archive", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }
    ]
  }));
  const handler = createStateHandler({ libraryRoot: tempRoot, indexPath, thumbnailDir: path.join(tempRoot, "thumbs") });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(res.body.videos[0].id, "video-1");
  assert.deepEqual(res.body.allFolders.map((folder) => folder.relativePath), ["Archive"]);
});

test("state handler decorates both visible and complete video arrays with translation status", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] },
    videos: [
      { id: "root", absolutePath: path.join(tempRoot, "root.mp4"), relativePath: "root.mp4", parentDir: ".", fileName: "root.mp4", translationEligible: true, hasSubtitle: false },
      { id: "nested", absolutePath: path.join(tempRoot, "Folder", "nested.mp4"), relativePath: "Folder/nested.mp4", parentDir: "Folder", fileName: "nested.mp4", translationEligible: true, hasSubtitle: false }
    ],
    folders: [{ relativePath: "Folder", displayName: "Folder", parentDir: ".", childFolderCount: 0, childVideoCount: 1 }]
  }));
  const decorateVideos = (videos) => videos.map((video) => ({
    ...video,
    translationStatus: video.id === "root" ? "queued" : "translating"
  }));
  const handler = createStateHandler({ libraryRoot: tempRoot, indexPath, decorateVideos });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.deepEqual(res.body.videos.map((video) => video.translationStatus), ["queued"]);
  assert.deepEqual(res.body.allVideos.map((video) => video.translationStatus), ["queued", "translating"]);
});

test("state handler can flatten videos from nested folders", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] },
    videos: [
      { id: "root-video", absolutePath: path.join(tempRoot, "root.mp4"), relativePath: "root.mp4", parentDir: ".", fileName: "root.mp4", translationEligible: true, hasSubtitle: false },
      { id: "nested-video", absolutePath: path.join(tempRoot, "Series", "Season 1", "clip.mp4"), relativePath: "Series/Season 1/clip.mp4", parentDir: "Series/Season 1", fileName: "clip.mp4", translationEligible: true, hasSubtitle: false }
    ],
    folders: [
      { relativePath: "Series", displayName: "Series", parentDir: ".", childFolderCount: 1, childVideoCount: 0 },
      { relativePath: "Series/Season 1", displayName: "Season 1", parentDir: "Series", childFolderCount: 0, childVideoCount: 1 }
    ]
  }));
  const handler = createStateHandler({ libraryRoot: tempRoot, indexPath, thumbnailDir: path.join(tempRoot, "thumbs") });
  const res = jsonResponse();

  await handler({ query: { dir: "Series", recursive: "true" } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(res.body.folders, []);
  assert.deepEqual(res.body.videos.map((video) => video.id), ["nested-video"]);
  assert.equal(res.body.recursive, true);
});

test("state handler returns formatted system storage stats", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createStateHandler({
    libraryRoot: tempRoot,
    indexPath,
    thumbnailDir: path.join(tempRoot, "thumbs"),
    getStorageStats: async () => ({
      total: 1000,
      used: 400,
      available: 600,
      totalLabel: "1000.0 B",
      usedLabel: "400.0 B",
      availableLabel: "600.0 B"
    })
  });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.deepEqual(res.body.storage, {
    total: 1000,
    used: 400,
    available: 600,
    totalLabel: "1000.0 B",
    usedLabel: "400.0 B",
    availableLabel: "600.0 B"
  });
});

test("state handler returns watcher status", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createStateHandler({
    libraryRoot: tempRoot,
    indexPath,
    thumbnailDir: path.join(tempRoot, "thumbs"),
    getWatcherStatus: () => ({ enabled: true, running: true, error: null })
  });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.equal(res.body.watcher.enabled, true);
  assert.equal(res.body.watcher.running, true);
});

test("state handler merges favorite and playback state into videos", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: path.join(tempRoot, "clip.mp4"), relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4", translationEligible: true, hasSubtitle: false }],
    folders: []
  }));
  await fs.writeFile(userStatePath, JSON.stringify({
    videos: {
      "video-1": { favorite: true, playCount: 2, lastPlayedAt: "2026-06-13T00:00:00.000Z" }
    }
  }));
  const handler = createStateHandler({ libraryRoot: tempRoot, indexPath, userStatePath });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.equal(res.body.videos[0].favorite, true);
  assert.equal(res.body.videos[0].playCount, 2);
  assert.equal(res.body.videos[0].lastPlayedAt, "2026-06-13T00:00:00.000Z");
});

test("state handler rescans when stored index belongs to another library root", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const oldRoot = path.join(tempRoot, "old");
  const newRoot = path.join(tempRoot, "new");
  const indexPath = path.join(tempRoot, "index.json");
  await fs.mkdir(newRoot);
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: oldRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "old-video", absolutePath: path.join(oldRoot, "clip.mp4"), relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  let rescanned = false;
  const handler = createStateHandler({
    libraryRoot: newRoot,
    indexPath,
    thumbnailDir: path.join(tempRoot, "thumbs"),
    runScan: async () => {
      rescanned = true;
      return {
        libraryRoot: newRoot,
        scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
        videos: [],
        folders: []
      };
    }
  });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.equal(rescanned, true);
  assert.equal(res.body.libraryRoot, newRoot);
  assert.deepEqual(res.body.videos, []);
});

test("state handler rescans a legacy index before missing translation metadata can mark MP4s unsupported", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-legacy-index-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    generatedAt: "2026-08-08T00:00:00.000Z",
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{
      id: "legacy-video",
      absolutePath: videoPath,
      relativePath: "clip.mp4",
      parentDir: ".",
      fileName: "clip.mp4"
    }],
    folders: []
  }));
  let scanCount = 0;
  const handler = createStateHandler({
    libraryRoot: tempRoot,
    indexPath,
    runScan: async () => {
      scanCount += 1;
      return {
        libraryRoot: tempRoot,
        generatedAt: "2026-08-09T00:00:00.000Z",
        scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
        videos: [{
          id: "legacy-video",
          absolutePath: videoPath,
          relativePath: "clip.mp4",
          parentDir: ".",
          fileName: "clip.mp4",
          translationEligible: true,
          hasSubtitle: false
        }],
        folders: []
      };
    },
    decorateVideos: (videos) => videos.map((video) => ({
      ...video,
      translationStatus: video.translationEligible ? null : "unsupported"
    }))
  });
  const res = jsonResponse();

  await handler({ query: { dir: "." } }, res);

  assert.equal(scanCount, 1);
  assert.equal(res.body.videos[0].translationEligible, true);
  assert.equal(res.body.videos[0].translationStatus, null);
});

test("events handler streams connected and scan events as SSE", () => {
  const broker = createScanEventBroker();
  const writes = [];
  let closeListener = null;
  const req = {
    on(eventName, listener) {
      if (eventName === "close") closeListener = listener;
    }
  };
  const res = {
    headers: {},
    setHeader(name, value) {
      this.headers[name] = value;
    },
    flushHeaders() {},
    write(chunk) {
      writes.push(chunk);
    }
  };
  const handler = createEventsHandler({ broker });

  handler(req, res);
  broker.publish("scan:complete", { accepted: 1 });

  assert.equal(res.headers["Content-Type"], "text/event-stream");
  assert.equal(writes[0], "event: connected\ndata: {\"ok\":true}\n\n");
  assert.equal(writes[1], "event: scan:complete\ndata: {\"accepted\":1}\n\n");

  closeListener();
  broker.publish("scan:start", { reason: "watch" });

  assert.equal(writes.length, 2);
});

test("events handler forwards translation lifecycle events as SSE", () => {
  const broker = createScanEventBroker();
  const writes = [];
  const req = { on() {} };
  const res = {
    setHeader() {},
    flushHeaders() {},
    write(chunk) { writes.push(chunk); }
  };
  createEventsHandler({ broker })(req, res);

  broker.publish("translation:update", { inputPath: "/library/clip.mp4", status: "queued" });
  broker.publish("translation:error", { message: "model unavailable" });
  broker.publish("translation:idle", {});

  assert.deepEqual(writes.slice(1), [
    "event: translation:update\ndata: {\"inputPath\":\"/library/clip.mp4\",\"status\":\"queued\"}\n\n",
    "event: translation:error\ndata: {\"message\":\"model unavailable\"}\n\n",
    "event: translation:idle\ndata: {}\n\n"
  ]);
});

test("favorite handler validates video IDs and persists favorite state", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: path.join(tempRoot, "clip.mp4"), relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createFavoriteHandler({ indexPath, userStatePath });
  const res = jsonResponse();

  await handler({ body: { id: "video-1", favorite: true } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(res.body.video.favorite, true);
  assert.equal((await readUserState(userStatePath)).videos["video-1"].favorite, true);
});

test("favorite handler rejects unknown video IDs", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createFavoriteHandler({ indexPath, userStatePath: path.join(tempRoot, "user-state.json") });
  const res = jsonResponse();

  await handler({ body: { id: "missing", favorite: true } }, res);

  assert.equal(res.statusCode, 404);
  assert.match(res.body.error, /Video not found/);
});

test("trash handler moves a video to trash and rescans", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const trashed = [];
  let scanned = false;
  await fs.writeFile(videoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => {
      scanned = true;
      return { scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1" } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(trashed, [videoPath]);
  assert.equal(scanned, true);
  assert.equal(res.body.ok, true);
  assert.equal(res.body.scan.accepted, 0);
});

test("trash handler moves a matching subtitle to trash with the video", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const subtitlePath = path.join(tempRoot, "clip.srt");
  const trashed = [];
  await fs.writeFile(videoPath, "");
  await fs.writeFile(subtitlePath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => ({ scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1" } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(trashed, [videoPath, subtitlePath]);
});

test("batch trash handler moves multiple videos and matching subtitles before one rescan", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const firstVideoPath = path.join(tempRoot, "one.mp4");
  const firstSubtitlePath = path.join(tempRoot, "one.srt");
  const secondVideoPath = path.join(tempRoot, "two.mp4");
  const trashed = [];
  let scanCount = 0;
  await fs.writeFile(firstVideoPath, "");
  await fs.writeFile(firstSubtitlePath, "");
  await fs.writeFile(secondVideoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] },
    videos: [
      { id: "video-1", absolutePath: firstVideoPath, relativePath: "one.mp4", parentDir: ".", fileName: "one.mp4" },
      { id: "video-2", absolutePath: secondVideoPath, relativePath: "two.mp4", parentDir: ".", fileName: "two.mp4" }
    ],
    folders: []
  }));
  const handler = createBatchTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => {
      scanCount += 1;
      return { scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { ids: ["video-1", "video-2"] } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(trashed, [firstVideoPath, firstSubtitlePath, secondVideoPath]);
  assert.equal(scanCount, 1);
  assert.deepEqual(res.body.moved, ["video-1", "video-2"]);
});

test("move handler moves a video and matching subtitle into another folder", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  const targetDir = path.join(tempRoot, "Target");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const subtitlePath = path.join(tempRoot, "clip.srt");
  let scanned = false;
  await fs.mkdir(targetDir);
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(subtitlePath, "subtitle");
  await fs.writeFile(userStatePath, JSON.stringify({
    videos: {
      "video-1": { favorite: true, playCount: 3, lastPlayedAt: "2026-06-24T00:00:00.000Z" }
    }
  }));
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  const handler = createMoveHandler({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath,
    runScan: async () => {
      scanned = true;
      return { scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1", targetDir: "Target" } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(await fs.readFile(path.join(targetDir, "clip.mp4"), "utf8"), "video");
  assert.equal(await fs.readFile(path.join(targetDir, "clip.srt"), "utf8"), "subtitle");
  const nextId = stableVideoId("Target/clip.mp4", await fs.stat(path.join(targetDir, "clip.mp4")));
  const nextUserState = await readUserState(userStatePath);
  assert.deepEqual(nextUserState.videos[nextId], {
    favorite: true,
    playCount: 3,
    lastPlayedAt: "2026-06-24T00:00:00.000Z",
    keptAt: null
  });
  assert.equal(nextUserState.videos["video-1"], undefined);
  await assert.rejects(() => fs.access(videoPath), /ENOENT/);
  await assert.rejects(() => fs.access(subtitlePath), /ENOENT/);
  assert.equal(scanned, true);
  assert.equal(res.body.ok, true);
});

test("batch move handler moves selected videos and matching subtitles with one rescan", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  const targetDir = path.join(tempRoot, "Target");
  const firstVideoPath = path.join(tempRoot, "one.mp4");
  const firstSubtitlePath = path.join(tempRoot, "one.srt");
  const secondVideoPath = path.join(tempRoot, "two.mp4");
  let scanCount = 0;
  await fs.mkdir(targetDir);
  await fs.writeFile(firstVideoPath, "one video");
  await fs.writeFile(firstSubtitlePath, "one subtitle");
  await fs.writeFile(secondVideoPath, "two video");
  await fs.writeFile(userStatePath, JSON.stringify({
    videos: {
      "video-1": { favorite: true, playCount: 3, lastPlayedAt: "2026-06-24T00:00:00.000Z" },
      "video-2": { favorite: false, playCount: 1, lastPlayedAt: "2026-06-25T00:00:00.000Z" }
    }
  }));
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] },
    videos: [
      { id: "video-1", absolutePath: firstVideoPath, relativePath: "one.mp4", parentDir: ".", fileName: "one.mp4" },
      { id: "video-2", absolutePath: secondVideoPath, relativePath: "two.mp4", parentDir: ".", fileName: "two.mp4" }
    ],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  const handler = createBatchMoveHandler({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath,
    runScan: async () => {
      scanCount += 1;
      return { scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { ids: ["video-1", "video-2"], targetDir: "Target" } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(await fs.readFile(path.join(targetDir, "one.mp4"), "utf8"), "one video");
  assert.equal(await fs.readFile(path.join(targetDir, "one.srt"), "utf8"), "one subtitle");
  assert.equal(await fs.readFile(path.join(targetDir, "two.mp4"), "utf8"), "two video");
  await assert.rejects(() => fs.access(firstVideoPath), /ENOENT/);
  await assert.rejects(() => fs.access(firstSubtitlePath), /ENOENT/);
  await assert.rejects(() => fs.access(secondVideoPath), /ENOENT/);
  assert.equal(scanCount, 1);
  assert.deepEqual(res.body.moved.map((video) => video.id), ["video-1", "video-2"]);

  const firstNextId = stableVideoId("Target/one.mp4", await fs.stat(path.join(targetDir, "one.mp4")));
  const secondNextId = stableVideoId("Target/two.mp4", await fs.stat(path.join(targetDir, "two.mp4")));
  const nextUserState = await readUserState(userStatePath);
  assert.equal(nextUserState.videos[firstNextId].favorite, true);
  assert.equal(nextUserState.videos[firstNextId].playCount, 3);
  assert.equal(nextUserState.videos[secondNextId].playCount, 1);
  assert.equal(nextUserState.videos["video-1"], undefined);
  assert.equal(nextUserState.videos["video-2"], undefined);
});

test("batch move handler rejects destination collisions before moving any file", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const targetDir = path.join(tempRoot, "Target");
  const sourcePath = path.join(tempRoot, "clip.mp4");
  const collidingPath = path.join(targetDir, "clip.mp4");
  let scanned = false;
  await fs.mkdir(targetDir);
  await fs.writeFile(sourcePath, "source");
  await fs.writeFile(collidingPath, "existing");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: sourcePath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  const handler = createBatchMoveHandler({
    libraryRoot: tempRoot,
    indexPath,
    runScan: async () => {
      scanned = true;
      return { scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { ids: ["video-1"], targetDir: "Target" } }, res);

  assert.equal(res.statusCode, 409);
  assert.match(res.body.error, /already exists/);
  assert.equal(await fs.readFile(sourcePath, "utf8"), "source");
  assert.equal(await fs.readFile(collidingPath, "utf8"), "existing");
  assert.equal(scanned, false);
});

test("batch create folder handler creates a folder and moves selected videos into it", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  const parentDir = path.join(tempRoot, "Parent");
  const firstVideoPath = path.join(tempRoot, "one.mp4");
  const firstSubtitlePath = path.join(tempRoot, "one.srt");
  const secondVideoPath = path.join(tempRoot, "two.mp4");
  let scanReason = "";
  await fs.mkdir(parentDir);
  await fs.writeFile(firstVideoPath, "one video");
  await fs.writeFile(firstSubtitlePath, "one subtitle");
  await fs.writeFile(secondVideoPath, "two video");
  await fs.writeFile(userStatePath, JSON.stringify({
    videos: {
      "video-1": { favorite: true, playCount: 2, lastPlayedAt: "2026-06-29T00:00:00.000Z" }
    }
  }));
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] },
    videos: [
      { id: "video-1", absolutePath: firstVideoPath, relativePath: "one.mp4", parentDir: ".", fileName: "one.mp4" },
      { id: "video-2", absolutePath: secondVideoPath, relativePath: "two.mp4", parentDir: ".", fileName: "two.mp4" }
    ],
    folders: [{ relativePath: "Parent", displayName: "Parent", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  const handler = createBatchCreateFolderHandler({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath,
    runScan: async (reason) => {
      scanReason = reason;
      return { scan: { status: "ready", accepted: 2, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { ids: ["video-1", "video-2"], parentDir: "Parent", folderName: "New Set" } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(res.body.relativePath, "Parent/New Set");
  assert.equal(await fs.readFile(path.join(parentDir, "New Set", "one.mp4"), "utf8"), "one video");
  assert.equal(await fs.readFile(path.join(parentDir, "New Set", "one.srt"), "utf8"), "one subtitle");
  assert.equal(await fs.readFile(path.join(parentDir, "New Set", "two.mp4"), "utf8"), "two video");
  await assert.rejects(() => fs.access(firstVideoPath), /ENOENT/);
  await assert.rejects(() => fs.access(firstSubtitlePath), /ENOENT/);
  await assert.rejects(() => fs.access(secondVideoPath), /ENOENT/);
  const nextUserState = await readUserState(userStatePath);
  const nextId = stableVideoId("Parent/New Set/one.mp4", await fs.stat(path.join(parentDir, "New Set", "one.mp4")));
  assert.equal(nextUserState.videos[nextId].favorite, true);
  assert.equal(nextUserState.videos["video-1"], undefined);
  assert.equal(scanReason, "create-folder");
});

test("move handlers reject a destination symlink that escapes the library", async (t) => {
  for (const operation of ["single", "batch"]) {
    await t.test(operation, async () => {
      const testRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-symlink-move-"));
      const libraryRoot = path.join(testRoot, "library");
      const externalRoot = path.join(testRoot, "external");
      const indexPath = path.join(libraryRoot, "index.json");
      const videoPath = path.join(libraryRoot, "clip.mp4");
      const targetLink = path.join(libraryRoot, "Escape");
      await fs.mkdir(libraryRoot);
      await fs.mkdir(externalRoot);
      await fs.symlink(externalRoot, targetLink, "dir");
      await fs.writeFile(videoPath, "video");
      await fs.writeFile(indexPath, JSON.stringify({
        libraryRoot,
        scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
        videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
        folders: []
      }));
      const options = {
        libraryRoot,
        indexPath,
        runScan: async () => assert.fail("escaping move must not rescan")
      };
      const handler = operation === "single"
        ? createMoveHandler(options)
        : createBatchMoveHandler(options);
      const body = operation === "single"
        ? { type: "video", id: "video-1", targetDir: "Escape" }
        : { ids: ["video-1"], targetDir: "Escape" };
      const res = jsonResponse();

      await handler({ body }, res);

      assert.equal(res.statusCode, 400);
      assert.match(res.body.error, /outside the active library root|symlink/i);
      assert.equal(await fs.readFile(videoPath, "utf8"), "video");
      await assert.rejects(() => fs.access(path.join(externalRoot, "clip.mp4")), /ENOENT/);
    });
  }
});

test("batch create folder rejects a parent symlink that escapes the library", async () => {
  const testRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-symlink-create-"));
  const libraryRoot = path.join(testRoot, "library");
  const externalRoot = path.join(testRoot, "external");
  const indexPath = path.join(libraryRoot, "index.json");
  const videoPath = path.join(libraryRoot, "clip.mp4");
  await fs.mkdir(libraryRoot);
  await fs.mkdir(externalRoot);
  await fs.symlink(externalRoot, path.join(libraryRoot, "Escape"), "dir");
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createBatchCreateFolderHandler({
    libraryRoot,
    indexPath,
    runScan: async () => assert.fail("escaping create-folder must not rescan")
  });
  const res = jsonResponse();

  await handler({ body: { ids: ["video-1"], parentDir: "Escape", folderName: "New" } }, res);

  assert.equal(res.statusCode, 400);
  assert.match(res.body.error, /outside the active library root|symlink/i);
  assert.equal(await fs.readFile(videoPath, "utf8"), "video");
  await assert.rejects(() => fs.access(path.join(externalRoot, "New")), /ENOENT/);
});

test("rename handler renames a video and matching subtitle", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const subtitlePath = path.join(tempRoot, "clip.srt");
  let scanned = false;
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(subtitlePath, "subtitle");
  await fs.writeFile(userStatePath, JSON.stringify({
    videos: {
      "video-1": { favorite: true, playCount: 1, lastPlayedAt: "2026-06-24T01:00:00.000Z" }
    }
  }));
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createRenameHandler({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath,
    runScan: async () => {
      scanned = true;
      return { scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1", newName: "renamed.mp4" } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(await fs.readFile(path.join(tempRoot, "renamed.mp4"), "utf8"), "video");
  assert.equal(await fs.readFile(path.join(tempRoot, "renamed.srt"), "utf8"), "subtitle");
  const nextId = stableVideoId("renamed.mp4", await fs.stat(path.join(tempRoot, "renamed.mp4")));
  const nextUserState = await readUserState(userStatePath);
  assert.deepEqual(nextUserState.videos[nextId], {
    favorite: true,
    playCount: 1,
    lastPlayedAt: "2026-06-24T01:00:00.000Z",
    keptAt: null
  });
  assert.equal(nextUserState.videos["video-1"], undefined);
  await assert.rejects(() => fs.access(videoPath), /ENOENT/);
  await assert.rejects(() => fs.access(subtitlePath), /ENOENT/);
  assert.equal(scanned, true);
  assert.equal(res.body.relativePath, "renamed.mp4");
});

test("rename handler renames a folder", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const folderPath = path.join(tempRoot, "Series");
  await fs.mkdir(folderPath);
  await fs.writeFile(path.join(folderPath, "clip.mp4"), "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: [{ relativePath: "Series", displayName: "Series", parentDir: ".", childFolderCount: 0, childVideoCount: 1 }]
  }));
  const handler = createRenameHandler({
    libraryRoot: tempRoot,
    indexPath,
    runScan: async () => ({ scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "folder", relativePath: "Series", newName: "Shows" } }, res);

  assert.equal(res.statusCode, 200);
  assert.equal(await fs.readFile(path.join(tempRoot, "Shows", "clip.mp4"), "utf8"), "video");
  await assert.rejects(() => fs.access(folderPath), /ENOENT/);
  assert.equal(res.body.relativePath, "Shows");
});

test("folder trash and rename reject paths beneath an escaping symlink", async (t) => {
  for (const operation of ["trash", "rename"]) {
    await t.test(operation, async () => {
      const testRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-symlink-folder-"));
      const libraryRoot = path.join(testRoot, "library");
      const externalRoot = path.join(testRoot, "external");
      const externalFolder = path.join(externalRoot, "Series");
      const indexPath = path.join(libraryRoot, "index.json");
      await fs.mkdir(libraryRoot);
      await fs.mkdir(externalRoot);
      await fs.mkdir(externalFolder);
      await fs.writeFile(path.join(externalFolder, "clip.mp4"), "video");
      await fs.symlink(externalRoot, path.join(libraryRoot, "Escape"), "dir");
      await fs.writeFile(indexPath, JSON.stringify({
        libraryRoot,
        scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
        videos: [],
        folders: []
      }));
      const options = {
        libraryRoot,
        indexPath,
        moveToTrash: async () => assert.fail("escaping folder must not be trashed"),
        runScan: async () => assert.fail("escaping folder must not be renamed")
      };
      const handler = operation === "trash"
        ? createTrashHandler(options)
        : createRenameHandler(options);
      const body = operation === "trash"
        ? { type: "folder", relativePath: "Escape/Series" }
        : { type: "folder", relativePath: "Escape/Series", newName: "Shows" };
      const res = jsonResponse();

      await handler({ body }, res);

      assert.equal(res.statusCode, 400);
      assert.match(res.body.error, /outside the active library root|symlink/i);
      assert.equal(await fs.readFile(path.join(externalFolder, "clip.mp4"), "utf8"), "video");
      await assert.rejects(() => fs.access(path.join(externalRoot, "Shows")), /ENOENT/);
    });
  }
});

const busyTranslationError = "Translation is queued or running. Wait for it to finish before moving or removing this item.";

async function createBusyVideoFixture() {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-busy-"));
  const indexPath = path.join(libraryRoot, "index.json");
  const userStatePath = path.join(libraryRoot, "user-state.json");
  const videoPath = path.join(libraryRoot, "clip.mp4");
  const targetDirPath = path.join(libraryRoot, "Target");
  await fs.mkdir(targetDirPath);
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "busy", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: [{ relativePath: "Target", displayName: "Target", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  return { libraryRoot, indexPath, userStatePath, videoPath, targetDirPath };
}

test("every video path-changing handler rejects an exact queued or running input", async (t) => {
  const cases = [
    {
      name: "single trash",
      createHandler: (fixture) => createTrashHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        moveToTrash: async () => assert.fail("busy video must not be trashed")
      }),
      body: { type: "video", id: "busy" }
    },
    {
      name: "batch trash",
      createHandler: (fixture) => createBatchTrashHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        moveToTrash: async () => assert.fail("busy video must not be trashed")
      }),
      body: { ids: ["busy"] }
    },
    {
      name: "single move",
      createHandler: (fixture) => createMoveHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        runScan: async () => assert.fail("busy video must not be moved")
      }),
      body: { type: "video", id: "busy", targetDir: "Target" }
    },
    {
      name: "batch move",
      createHandler: (fixture) => createBatchMoveHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        runScan: async () => assert.fail("busy video must not be moved")
      }),
      body: { ids: ["busy"], targetDir: "Target" }
    },
    {
      name: "batch create folder and move",
      createHandler: (fixture) => createBatchCreateFolderHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        runScan: async () => assert.fail("busy video must not be moved")
      }),
      body: { ids: ["busy"], parentDir: ".", folderName: "Created" }
    },
    {
      name: "video rename",
      createHandler: (fixture) => createRenameHandler({
        ...fixture,
        isBusyPath: (candidate) => candidate === fixture.videoPath,
        runScan: async () => assert.fail("busy video must not be renamed")
      }),
      body: { type: "video", id: "busy", newName: "renamed.mp4" }
    }
  ];

  for (const testCase of cases) {
    await t.test(testCase.name, async () => {
      const fixture = await createBusyVideoFixture();
      const handler = testCase.createHandler(fixture);
      const res = jsonResponse();

      await handler({ body: testCase.body }, res);

      assert.equal(res.statusCode, 409);
      assert.deepEqual(res.body, { error: busyTranslationError });
      assert.equal(await fs.readFile(fixture.videoPath, "utf8"), "video");
      await assert.rejects(() => fs.access(path.join(fixture.targetDirPath, "clip.mp4")), /ENOENT/);
      await assert.rejects(() => fs.access(path.join(fixture.libraryRoot, "renamed.mp4")), /ENOENT/);
      await assert.rejects(() => fs.access(path.join(fixture.libraryRoot, "Created")), /ENOENT/);
    });
  }
});

test("folder rename and trash reject recursively busy descendants", async (t) => {
  for (const operation of ["trash", "rename"]) {
    await t.test(operation, async () => {
      const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-busy-folder-"));
      const indexPath = path.join(libraryRoot, "index.json");
      const folderPath = path.join(libraryRoot, "Series");
      await fs.mkdir(folderPath);
      await fs.writeFile(path.join(folderPath, "queued.mp4"), "video");
      await fs.writeFile(indexPath, JSON.stringify({
        libraryRoot,
        scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
        videos: [],
        folders: [{ relativePath: "Series", displayName: "Series", parentDir: ".", childFolderCount: 0, childVideoCount: 1 }]
      }));
      const recursiveChecks = [];
      const options = {
        libraryRoot,
        indexPath,
        isBusyPath(candidate, busyOptions) {
          recursiveChecks.push({ candidate, busyOptions });
          return candidate === folderPath && busyOptions?.recursive === true;
        },
        moveToTrash: async () => assert.fail("busy folder must not be trashed"),
        runScan: async () => assert.fail("busy folder must not be renamed")
      };
      const handler = operation === "trash"
        ? createTrashHandler(options)
        : createRenameHandler(options);
      const body = operation === "trash"
        ? { type: "folder", relativePath: "Series" }
        : { type: "folder", relativePath: "Series", newName: "Shows" };
      const res = jsonResponse();

      await handler({ body }, res);

      assert.equal(res.statusCode, 409);
      assert.deepEqual(res.body, { error: busyTranslationError });
      assert.deepEqual(recursiveChecks, [{ candidate: folderPath, busyOptions: { recursive: true } }]);
      assert.equal(await fs.readFile(path.join(folderPath, "queued.mp4"), "utf8"), "video");
      await assert.rejects(() => fs.access(path.join(libraryRoot, "Shows")), /ENOENT/);
    });
  }
});

test("trash handler rejects video paths outside the library root", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const outsideRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-outside-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(outsideRoot, "clip.mp4");
  const trashed = [];
  await fs.writeFile(videoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "../clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => ({ scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1" } }, res);

  assert.equal(res.statusCode, 400);
  assert.match(res.body.error, /outside the active library root/);
  assert.deepEqual(trashed, []);
});

test("trash handler moves a folder to trash and rescans", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const folderPath = path.join(tempRoot, "Series");
  const trashed = [];
  let scanned = false;
  await fs.mkdir(folderPath);
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: [{ relativePath: "Series", displayName: "Series", parentDir: ".", childFolderCount: 0, childVideoCount: 0 }]
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => {
      scanned = true;
      return { scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } };
    }
  });
  const res = jsonResponse();

  await handler({ body: { type: "folder", relativePath: "Series" } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(trashed, [folderPath]);
  assert.equal(scanned, true);
  assert.equal(res.body.ok, true);
});

test("trash handler rejects folder paths outside the library root", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const trashed = [];
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => ({ scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "folder", relativePath: "../outside" } }, res);

  assert.equal(res.statusCode, 400);
  assert.match(res.body.error, /outside the active library root/);
  assert.deepEqual(trashed, []);
});

test("trash handler refuses to move the library root folder", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const trashed = [];
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    moveToTrash: async (targetPath) => trashed.push(targetPath),
    runScan: async () => ({ scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "folder", relativePath: "." } }, res);

  assert.equal(res.statusCode, 400);
  assert.match(res.body.error, /library root/);
  assert.deepEqual(trashed, []);
});

test("movePathToTrash falls back to the user Trash directory when Finder is unavailable", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-trash-"));
  const trashDir = path.join(tempRoot, ".Trash");
  const targetPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(targetPath, "not a real video");

  await movePathToTrash(targetPath, {
    platform: "darwin",
    trashDir,
    runAppleScript: async () => {
      throw new Error("Can’t get application \"Finder\". (-1728)");
    }
  });

  await assert.rejects(() => fs.access(targetPath), /ENOENT/);
  assert.equal(await fs.readFile(path.join(trashDir, "clip.mp4"), "utf8"), "not a real video");
});

test("play handler rejects unknown videos", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  const handler = createPlayHandler({ libraryRoot: tempRoot, indexPath, launch: () => {} });
  const res = jsonResponse();

  await handler({ body: { id: "missing" } }, res);

  assert.equal(res.statusCode, 404);
  assert.match(res.body.error, /Video not found/);
});

test("play handler reports launcher failures", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(videoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createPlayHandler({
    libraryRoot: tempRoot,
    indexPath,
    launch: async () => {
      throw new Error("automation denied");
    }
  });
  const res = jsonResponse();

  await handler({ body: { id: "video-1" } }, res);

  assert.equal(res.statusCode, 500);
  assert.match(res.body.error, /automation denied/);
});

test("play handler records playback after successful launch", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const calls = [];
  await fs.writeFile(videoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createPlayHandler({
    libraryRoot: tempRoot,
    indexPath,
    launch: async () => {},
    recordPlaybackState: async (id) => calls.push(id)
  });
  const res = jsonResponse();

  await handler({ body: { id: "video-1" } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(calls, ["video-1"]);
});

test("play handler forwards mute and latest launch options", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  const calls = [];
  await fs.writeFile(videoPath, "");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createPlayHandler({
    libraryRoot: tempRoot,
    indexPath,
    launch: async (absolutePath, options) => calls.push({ absolutePath, options }),
    recordPlaybackState: async () => {}
  });
  const res = jsonResponse();

  await handler({ body: { id: "video-1", mute: false, latest: true, recursive: true } }, res);

  assert.equal(res.statusCode, 200);
  assert.deepEqual(calls, [{
    absolutePath: videoPath,
    options: { mute: false, latest: true, recursive: true }
  }]);
});

test("automatic playback rechecks the current output and manual choices bypass detection", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-auto-audio-"));
  const videoPath = path.join(tempRoot, "clip.mp4");
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(videoPath, "video");
  await fs.writeFile(indexPath, JSON.stringify({ videos: [{ id: "clip", absolutePath: videoPath }] }));
  const outputs = [
    { name: "AirPods", kind: "headphones", defaultMute: false },
    { name: "MacBook Speakers", kind: "speakers", defaultMute: true }
  ];
  const launches = [];
  let detections = 0;
  const handler = createPlayHandler({
    libraryRoot: tempRoot, indexPath,
    getAudioOutput: async () => outputs[detections++],
    launch: async (_path, options) => launches.push(options.mute),
    recordPlaybackState: async () => {}
  });
  for (const mute of ["auto", "auto", false, true]) {
    const response = jsonResponse();
    await handler({ body: { id: "clip", mute } }, response);
    assert.equal(response.statusCode, 200);
  }
  assert.deepEqual(launches, [false, true, false, true]);
  assert.equal(detections, 2);
});

test("keep handler records and clears the keep decision", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    videos: [{ id: "video-1", absolutePath: path.join(tempRoot, "clip.mp4"), relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4" }],
    folders: []
  }));
  const handler = createKeepHandler({ indexPath, userStatePath });

  const kept = jsonResponse();
  await handler({ body: { id: "video-1", kept: true } }, kept);
  assert.equal(kept.statusCode, 200);
  assert.equal(typeof kept.body.video.keptAt, "string");

  const cleared = jsonResponse();
  await handler({ body: { id: "video-1", kept: false } }, cleared);
  assert.equal(cleared.body.video.keptAt, null);
  assert.equal((await readUserState(userStatePath)).videos["video-1"], undefined);
});

test("trash handlers record deletion history only when a user state path is configured", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-api-"));
  const indexPath = path.join(tempRoot, "index.json");
  const userStatePath = path.join(tempRoot, "user-state.json");
  const videoPath = path.join(tempRoot, "clip.mp4");
  await fs.writeFile(videoPath, "");
  await fs.writeFile(userStatePath, JSON.stringify({ videos: { "video-1": { playCount: 2 } } }));
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 1, excluded: 0, skipped: 0, errors: [] },
    videos: [{ id: "video-1", absolutePath: videoPath, relativePath: "clip.mp4", parentDir: ".", fileName: "clip.mp4", size: 4096 }],
    folders: []
  }));
  const handler = createTrashHandler({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath,
    moveToTrash: async () => {},
    runScan: async () => ({ scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] } })
  });
  const res = jsonResponse();

  await handler({ body: { type: "video", id: "video-1" } }, res);

  assert.equal(res.statusCode, 200);
  const state = await readUserState(userStatePath);
  assert.equal(state.videos["video-1"], undefined);
  assert.equal(state.deletions.length, 1);
  assert.equal(state.deletions[0].size, 4096);
  assert.equal(state.deletions[0].playCount, 2);
});
