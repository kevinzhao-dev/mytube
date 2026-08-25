import test from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { EventEmitter } from "node:events";
import { PassThrough } from "node:stream";
import fs from "node:fs/promises";
import http from "node:http";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createApp } from "../src/server/app.mjs";
import { installGracefulShutdown, startServer } from "../src/server/server.mjs";
import { createTranslationManager } from "../src/server/translationManager.mjs";

const testDir = path.dirname(fileURLToPath(import.meta.url));
const appRoot = path.resolve(testDir, "..");
const serverEntrypoint = path.join(appRoot, "src/server/server.mjs");

function listen(server) {
  return new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", () => {
      server.off("error", reject);
      resolve(server.address().port);
    });
  });
}

function waitForExit(child, timeoutMs = 3000) {
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("Browser child did not exit after listen failure")), timeoutMs);
    child.once("error", reject);
    child.once("exit", (code, signal) => {
      clearTimeout(timeout);
      resolve({ code, signal });
    });
  });
}

function settleWithin(promise, timeoutMs = 500) {
  return Promise.race([
    promise.then(
      (value) => ({ status: "fulfilled", value }),
      (reason) => ({ status: "rejected", reason })
    ),
    new Promise((resolve) => setTimeout(() => resolve({ status: "deadline" }), timeoutMs))
  ]);
}

function captureStartServerListen(runtimeConfig) {
  const server = new EventEmitter();
  server.close = (callback) => callback?.();
  const listenCalls = [];
  const app = {
    locals: { closeResources: async () => {} },
    listen(...args) {
      listenCalls.push(args);
      return server;
    }
  };
  const readyMessages = [];
  const processLike = { exitCode: undefined, once() {} };
  startServer({
    runtimeConfig,
    createAppFn: () => app,
    processLike,
    reportReady: (message) => readyMessages.push(message),
    reportError: (message) => assert.fail(message)
  });
  return { listenCalls, readyMessages };
}

test("startServer adopts an inherited listener without rebinding host and port", () => {
  const { listenCalls, readyMessages } = captureStartServerListen({
    host: "127.0.0.1",
    port: 5176,
    listenFd: 3
  });

  assert.equal(listenCalls.length, 1);
  assert.deepEqual(listenCalls[0].slice(0, -1), [{ fd: 3 }]);
  listenCalls[0].at(-1)();
  assert.deepEqual(readyMessages, [
    "video-browser backend listening at http://127.0.0.1:5176"
  ]);
});

test("startServer keeps the host and port listener without an inherited descriptor", () => {
  const { listenCalls, readyMessages } = captureStartServerListen({
    host: "127.0.0.1",
    port: 5174,
    listenFd: null
  });

  assert.equal(listenCalls.length, 1);
  assert.deepEqual(listenCalls[0].slice(0, -1), [5174, "127.0.0.1"]);
  listenCalls[0].at(-1)();
  assert.deepEqual(readyMessages, [
    "video-browser backend listening at http://127.0.0.1:5174"
  ]);
});

test("startServer refuses a non-loopback listener", () => {
  assert.throws(
    () => captureStartServerListen({ host: "0.0.0.0", port: 5174, listenFd: null }),
    /loopback/
  );
});

test("server closes app resources and exits when its address is already in use", async (t) => {
  const unrelated = net.createServer();
  const port = await listen(unrelated);
  t.after(() => unrelated.close());

  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-listen-failure-"));
  const libraryRoot = path.join(tempRoot, "library");
  const stateDir = path.join(libraryRoot, ".mytube");
  const distDir = path.join(tempRoot, "web");
  await fs.mkdir(path.join(stateDir, "thumbnails"), { recursive: true });
  await fs.mkdir(distDir);
  await fs.writeFile(path.join(distDir, "index.html"), "<html></html>");

  let stderr = "";
  const child = spawn(process.execPath, [serverEntrypoint], {
    cwd: appRoot,
    env: {
      ...process.env,
      VIDEO_BROWSER_ROOT: libraryRoot,
      VIDEO_BROWSER_INDEX_PATH: path.join(stateDir, "index.json"),
      VIDEO_BROWSER_USER_STATE_PATH: path.join(stateDir, "user-state.json"),
      VIDEO_BROWSER_THUMBNAIL_DIR: path.join(stateDir, "thumbnails"),
      VIDEO_BROWSER_DIST_DIR: distDir,
      VIDEO_BROWSER_PLAYER: "/usr/bin/true",
      VIDEO_BROWSER_TRANSLATOR: "/usr/bin/true",
      VIDEO_BROWSER_TRANSLATOR_RUNNER: "/usr/bin/true",
      VIDEO_TRANSLATOR_WORKSPACE_ROOT: path.join(tempRoot, "translation-workspace"),
      VIDEO_BROWSER_HOST: "127.0.0.1",
      VIDEO_BROWSER_PORT: String(port),
      VIDEO_BROWSER_LAUNCH_NONCE: "listen-failure-nonce"
    },
    stdio: ["ignore", "ignore", "pipe"]
  });
  child.stderr.setEncoding("utf8");
  child.stderr.on("data", (chunk) => { stderr += chunk; });
  t.after(() => {
    if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
  });

  const exit = await waitForExit(child);

  assert.equal(exit.code, 1);
  assert.equal(exit.signal, null);
  assert.match(stderr, /address already in use|EADDRINUSE/);
});

test("signal shutdown runs once and awaits resources before closing HTTP", async () => {
  const handlers = new Map();
  const processLike = {
    exitCode: undefined,
    once(signal, handler) { handlers.set(signal, handler); }
  };
  const order = [];
  let releaseResources;
  const resourcesClosed = new Promise((resolve) => { releaseResources = resolve; });
  const server = {
    close(callback) {
      order.push("http");
      callback();
    }
  };
  const shutdown = installGracefulShutdown({
    processLike,
    server,
    closeResources: async () => {
      order.push("resources:start");
      await resourcesClosed;
      order.push("resources:end");
    },
    reportError: () => assert.fail("successful cleanup must not report an error")
  });

  const first = shutdown("SIGINT");
  const second = shutdown("SIGTERM");
  await Promise.resolve();
  assert.deepEqual(order, ["resources:start"]);

  releaseResources();
  await Promise.all([first, second]);

  assert.deepEqual(order, ["resources:start", "resources:end", "http"]);
  assert.equal(processLike.exitCode, undefined);
  assert.equal(handlers.has("SIGINT"), true);
  assert.equal(handlers.has("SIGTERM"), true);
});

test("signal shutdown reports cleanup failure, closes HTTP, and sets a failing exit code", async () => {
  const processLike = { exitCode: undefined, once() {} };
  const reported = [];
  let closeCount = 0;
  const shutdown = installGracefulShutdown({
    processLike,
    server: { close(callback) { closeCount += 1; callback(); } },
    closeResources: async () => { throw new Error("watcher stop failed"); },
    reportError: (error) => reported.push(error.message)
  });

  await shutdown("SIGTERM");

  assert.equal(processLike.exitCode, 1);
  assert.equal(closeCount, 1);
  assert.deepEqual(reported, ["watcher stop failed"]);
});

test("queue runner cleanup failure reaches app shutdown while HTTP still closes", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-runner-cleanup-"));
  t.after(() => fs.rm(tempRoot, { recursive: true, force: true }));
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  child.stderr = new PassThrough();
  child.pid = 54321;
  let groupAlive = true;
  const manager = createTranslationManager({
    translatorCommand: "/fake/video-translator",
    translatorRunner: "/fake/run.sh",
    translationWorkspaceRoot: "/fake/workspace",
    initialSnapshot: {
      jobs: [{
        id: 1,
        inputPath: "/library/work.mp4",
        mode: "whole",
        status: "queued",
        tasks: [{ status: "queued" }]
      }]
    },
    execFileFn: async () => { throw new Error("unexpected command"); },
    spawnFn: () => child,
    setIntervalFn: () => ({ fakeTimer: true }),
    clearIntervalFn: () => {},
    runnerTermGraceMs: 20,
    runnerKillWaitMs: 50,
    processKillFn: (_target, signal) => {
      if (signal === 0) {
        if (groupAlive) return true;
        const error = new Error("no such group");
        error.code = "ESRCH";
        throw error;
      }
      if (signal === "SIGTERM") {
        groupAlive = false;
        queueMicrotask(() => child.emit("exit", 70, null));
      }
      return true;
    }
  });
  await manager.reconcile();
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath: path.join(tempRoot, "index.json"),
    userStatePath: path.join(tempRoot, "user-state.json"),
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: () => manager.close(),
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const processLike = { exitCode: undefined, once() {} };
  const reported = [];
  let httpCloseCount = 0;
  const shutdown = installGracefulShutdown({
    processLike,
    server: { close(callback) { httpCloseCount += 1; callback(); } },
    closeResources: () => app.locals.closeResources(),
    reportError: (error) => reported.push(error.message)
  });

  await shutdown("SIGTERM");

  assert.equal(processLike.exitCode, 1);
  assert.equal(httpCloseCount, 1);
  assert.deepEqual(reported, ["Failed to close Browser resources."]);
});

test("signal shutdown bounds stuck resource cleanup and still closes HTTP", async () => {
  const processLike = { exitCode: undefined, once() {} };
  const reported = [];
  let closeCount = 0;
  const shutdown = installGracefulShutdown({
    processLike,
    server: { close(callback) { closeCount += 1; callback(); } },
    closeResources: async () => new Promise(() => {}),
    cleanupTimeoutMs: 20,
    httpCloseTimeoutMs: 20,
    reportError: (error) => reported.push(error.message)
  });

  const outcome = await settleWithin(shutdown("SIGTERM"), 250);

  assert.equal(outcome.status, "fulfilled");
  assert.equal(processLike.exitCode, 1);
  assert.equal(closeCount, 1);
  assert.equal(reported.length, 1);
  assert.match(reported[0], /resource cleanup timed out after 20 ms/i);
});

test("signal shutdown force-closes HTTP connections at the HTTP deadline", async () => {
  const processLike = { exitCode: undefined, once() {} };
  const reported = [];
  let closeCount = 0;
  let forceCloseCount = 0;
  const shutdown = installGracefulShutdown({
    processLike,
    server: {
      close() { closeCount += 1; },
      closeAllConnections() { forceCloseCount += 1; }
    },
    closeResources: async () => {},
    cleanupTimeoutMs: 20,
    httpCloseTimeoutMs: 20,
    reportError: (error) => reported.push(error.message)
  });

  const outcome = await settleWithin(shutdown("SIGTERM"), 250);

  assert.equal(outcome.status, "fulfilled");
  assert.equal(processLike.exitCode, 1);
  assert.equal(closeCount, 1);
  assert.equal(forceCloseCount, 1);
  assert.equal(reported.length, 1);
  assert.match(reported[0], /HTTP server close timed out after 20 ms/i);
});

test("signal shutdown ends an open SSE response before waiting for HTTP close", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-sse-shutdown-"));
  const indexPath = path.join(tempRoot, "index.json");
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
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    createTranslationManagerFn: () => ({
      start: async () => {},
      close: async () => {},
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const server = app.listen(0, "127.0.0.1");
  await new Promise((resolve, reject) => {
    server.once("listening", resolve);
    server.once("error", reject);
  });
  t.after(() => {
    server.closeAllConnections?.();
    server.close();
  });
  const port = server.address().port;
  const request = http.get(`http://127.0.0.1:${port}/api/events`);
  t.after(() => request.destroy());
  const response = await new Promise((resolve, reject) => {
    request.once("response", resolve);
    request.once("error", reject);
  });
  await new Promise((resolve) => response.once("data", resolve));
  const responseEnded = new Promise((resolve) => response.once("end", resolve));
  const shutdown = installGracefulShutdown({
    processLike: { once() {}, exitCode: undefined },
    server,
    closeResources: () => app.locals.closeResources(),
    reportError: (error) => assert.fail(error.message)
  });

  await Promise.race([
    shutdown("SIGTERM"),
    new Promise((_, reject) => setTimeout(() => reject(new Error("shutdown hung on open SSE response")), 500))
  ]);
  await Promise.race([
    responseEnded,
    new Promise((_, reject) => setTimeout(() => reject(new Error("SSE client did not receive response end")), 500))
  ]);

  assert.equal(response.complete, true);
});

test("signal shutdown ends open SSE and closes HTTP when app resource startup never settles", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-stuck-sse-shutdown-"));
  const indexPath = path.join(tempRoot, "index.json");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot: tempRoot,
    scan: { status: "ready", accepted: 0, excluded: 0, skipped: 0, errors: [] },
    videos: [],
    folders: []
  }));
  let managerCloseCount = 0;
  const app = createApp({
    libraryRoot: tempRoot,
    indexPath,
    userStatePath: path.join(tempRoot, "user-state.json"),
    distDir: path.join(tempRoot, "missing-dist"),
    startWatcher: false,
    resourceCloseTimeoutMs: 30,
    createTranslationManagerFn: () => ({
      start: async () => new Promise(() => {}),
      close: async () => {
        managerCloseCount += 1;
        return new Promise(() => {});
      },
      submitPaths: async () => ({ queuedPaths: [], duplicatePaths: [], failures: [] }),
      decorateVideos: (videos) => videos,
      isBusyPath: () => false
    })
  });
  const server = app.listen(0, "127.0.0.1");
  await new Promise((resolve, reject) => {
    server.once("listening", resolve);
    server.once("error", reject);
  });
  t.after(async () => {
    server.closeAllConnections?.();
    server.close();
    await fs.rm(tempRoot, { recursive: true, force: true });
  });
  const request = http.get(`http://127.0.0.1:${server.address().port}/api/events`);
  t.after(() => request.destroy());
  const response = await new Promise((resolve, reject) => {
    request.once("response", resolve);
    request.once("error", reject);
  });
  await new Promise((resolve) => response.once("data", resolve));
  const responseEnded = new Promise((resolve) => response.once("end", resolve));
  const processLike = { once() {}, exitCode: undefined };
  const reported = [];
  const shutdown = installGracefulShutdown({
    processLike,
    server,
    closeResources: () => app.locals.closeResources(),
    cleanupTimeoutMs: 100,
    httpCloseTimeoutMs: 100,
    reportError: (error) => reported.push(error.message)
  });

  const [shutdownOutcome, responseOutcome] = await Promise.all([
    settleWithin(shutdown("SIGTERM"), 500),
    settleWithin(responseEnded, 500)
  ]);

  assert.equal(shutdownOutcome.status, "fulfilled");
  assert.equal(responseOutcome.status, "fulfilled");
  assert.equal(response.complete, true);
  assert.equal(managerCloseCount, 1);
  assert.equal(processLike.exitCode, 1);
  assert.equal(reported.length, 1);
  assert.match(reported[0], /Browser resource cleanup timed out after 30 ms/i);
});
