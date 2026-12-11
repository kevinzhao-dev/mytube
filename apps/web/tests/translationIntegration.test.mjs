import test from "node:test";
import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { PassThrough } from "node:stream";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { createApp } from "../src/server/app.mjs";
import { createTranslationManager } from "../src/server/translationManager.mjs";
import { stableVideoId } from "../src/server/scanner.mjs";

function listen(app) {
  return new Promise((resolve, reject) => {
    const server = app.listen(0, "127.0.0.1", () => {
      server.off("error", reject);
      resolve({ server, baseUrl: `http://127.0.0.1:${server.address().port}` });
    });
    server.once("error", reject);
  });
}

function closeServer(server) {
  return new Promise((resolve, reject) => {
    server.close((error) => error ? reject(error) : resolve());
  });
}

function createSseClient(url) {
  const controller = new AbortController();
  const events = [];
  const waiters = new Set();
  let reader;
  let readPromise;

  function dispatch(event) {
    events.push(event);
    for (const waiter of [...waiters]) {
      if (waiter.type !== event.type || !waiter.predicate(event.payload)) continue;
      clearTimeout(waiter.timeout);
      waiters.delete(waiter);
      waiter.resolve(event);
    }
  }

  function parseBlock(block) {
    let type = "message";
    const data = [];
    for (const line of block.split("\n")) {
      if (line.startsWith("event: ")) type = line.slice(7);
      if (line.startsWith("data: ")) data.push(line.slice(6));
    }
    if (!data.length) return;
    dispatch({ type, payload: JSON.parse(data.join("\n")) });
  }

  async function open() {
    const response = await fetch(url, { signal: controller.signal });
    assert.equal(response.status, 200);
    reader = response.body.getReader();
    const decoder = new TextDecoder();
    let buffer = "";
    readPromise = (async () => {
      try {
        while (true) {
          const { done, value } = await reader.read();
          if (done) break;
          buffer += decoder.decode(value, { stream: true }).replaceAll("\r\n", "\n");
          let boundary;
          while ((boundary = buffer.indexOf("\n\n")) !== -1) {
            const block = buffer.slice(0, boundary);
            buffer = buffer.slice(boundary + 2);
            parseBlock(block);
          }
        }
      } catch (error) {
        if (error?.name !== "AbortError") throw error;
      }
    })();
  }

  function waitFor(type, predicate = () => true, timeoutMs = 2000) {
    const existing = events.find((event) => event.type === type && predicate(event.payload));
    if (existing) return Promise.resolve(existing);
    return new Promise((resolve, reject) => {
      const waiter = { type, predicate, resolve, reject, timeout: null };
      waiter.timeout = setTimeout(() => {
        waiters.delete(waiter);
        reject(new Error(`Timed out waiting for SSE event ${type}`));
      }, timeoutMs);
      waiters.add(waiter);
    });
  }

  async function close() {
    controller.abort();
    await reader?.cancel().catch(() => {});
    await readPromise?.catch(() => {});
    for (const waiter of waiters) {
      clearTimeout(waiter.timeout);
      waiter.reject(new Error("SSE client closed"));
    }
    waiters.clear();
  }

  return { open, waitFor, close };
}

class FakeDrainChild extends EventEmitter {
  exitCode = null;
  signalCode = null;
  terminationSignal = null;

  constructor() {
    super();
    this.stdout = new PassThrough();
    this.stderr = new PassThrough();
  }

  kill(signal) {
    if (this.terminationSignal !== null) return false;
    this.terminationSignal = signal;
    setImmediate(() => {
      this.signalCode = signal;
      this.emit("exit", null, signal);
      this.emit("close", null, signal);
    });
    return true;
  }
}

function createFakeTranslatorFixture() {
  const snapshot = { jobs: [] };
  const drainChildren = [];
  let nextJobId = 1;

  async function execFileFn(command, args) {
    if (
      command === "/fake/translator"
      && args.join(" ") === "queue-status --json --page-size 100"
    ) {
      return {
        stdout: JSON.stringify({ ...snapshot, nextCursor: null }),
        stderr: ""
      };
    }
    if (command === "/fake/runner" && args.join(" ") === "preflight --json --plain") {
      return { stdout: JSON.stringify({ ok: true, errors: [] }), stderr: "" };
    }
    if (command === "/fake/runner" && args.slice(0, 3).join(" ") === "--queue-submit --queue-mode whole") {
      const policyIndex = args.indexOf("--containment-policy");
      const endpointPolicyIndex = args.indexOf("--translator-endpoint-policy");
      const logicalInputIndex = args.indexOf("--logical-input-path");
      assert.notEqual(policyIndex, -1, "Web submissions include a containment policy");
      assert.notEqual(endpointPolicyIndex, -1, "Web submissions include an endpoint policy");
      assert.equal(args[endpointPolicyIndex + 1], "managed");
      assert.notEqual(logicalInputIndex, -1, "Web submissions preserve the logical input path");
      const inputPath = args[logicalInputIndex + 1];
      const jobId = nextJobId++;
      snapshot.jobs.push({
        id: jobId,
        inputPath,
        canonicalInputPath: args.at(-1),
        containmentPolicy: args[policyIndex + 1],
        translatorEndpointPolicy: args[endpointPolicyIndex + 1],
        workspaceRoot: "/fake/workspace",
        mode: "whole",
        status: "queued",
        disposition: "",
        tasks: [{
          id: jobId,
          jobId,
          stage: "whole",
          status: "queued",
          workerId: "",
          attempt: 0,
          availableAtMs: 0,
          leasedUntilMs: 0,
          leaseGeneration: 0,
          error: ""
        }]
      });
      return { stdout: "", stderr: "" };
    }
    throw new Error(`Unexpected fake Translator command: ${command} ${args.join(" ")}`);
  }

  function spawnFn(command, args) {
    assert.equal(command, "/fake/runner");
    assert.deepEqual(args.slice(0, 2), ["queue-drain", "--worker-id"]);
    assert.deepEqual(args.slice(-2), ["--plain", "--json-events"]);
    const child = new FakeDrainChild();
    drainChildren.push(child);
    setImmediate(() => {
      child.stdout.write(
        "{\"type\":\"endpoint\",\"action\":\"reused\","
          + "\"model\":\"qwen3.8-27b-local\","
          + "\"baseUrl\":\"http://127.0.0.1:18081/v1\"}\n"
      );
    });
    return child;
  }

  function markRunning(inputPath) {
    const job = snapshot.jobs.find((candidate) => candidate.inputPath === inputPath);
    assert.ok(job, `queued fake job exists for ${inputPath}`);
    job.status = "running";
    job.tasks[0].status = "running";
    job.tasks[0].workerId = "fake-web-worker";
  }

  function markSucceeded(inputPath) {
    const job = snapshot.jobs.find((candidate) => candidate.inputPath === inputPath);
    job.status = "succeeded";
    job.tasks[0].status = "succeeded";
  }

  return { execFileFn, spawnFn, markRunning, markSucceeded, drainChildren };
}

async function createIndexedVideo(libraryRoot, fileName) {
  const absolutePath = path.join(libraryRoot, fileName);
  const stats = await fs.stat(absolutePath);
  return {
    id: stableVideoId(fileName, stats),
    absolutePath,
    relativePath: fileName,
    parentDir: ".",
    fileName,
    size: stats.size,
    sizeLabel: `${stats.size} B`,
    modifiedTime: new Date(stats.mtimeMs).toISOString(),
    duration: null,
    translationEligible: path.extname(fileName).toLowerCase() === ".mp4",
    hasSubtitle: fileName === "translated.mp4",
    snapshots: []
  };
}

test("Web translation runs one eligible selection through HTTP, SSE, and graceful shutdown", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-translation-integration-"));
  const libraryRoot = path.join(tempRoot, "library");
  const stateRoot = path.join(libraryRoot, ".mytube");
  const indexPath = path.join(stateRoot, "index.json");
  const thumbnailDir = path.join(stateRoot, "thumbnails");
  await fs.mkdir(thumbnailDir, { recursive: true });
  await fs.writeFile(path.join(libraryRoot, "ready.mp4"), "ready video");
  await fs.writeFile(path.join(libraryRoot, "translated.mp4"), "translated video");
  await fs.writeFile(path.join(libraryRoot, "translated.srt"), "existing subtitle");
  await fs.writeFile(path.join(libraryRoot, "unsupported.mkv"), "unsupported video");

  const videos = await Promise.all([
    createIndexedVideo(libraryRoot, "ready.mp4"),
    createIndexedVideo(libraryRoot, "translated.mp4"),
    createIndexedVideo(libraryRoot, "unsupported.mkv")
  ]);
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot,
    generatedAt: new Date().toISOString(),
    scan: { status: "ready", accepted: 3, excluded: 0, skipped: 0, errors: [] },
    videos,
    folders: []
  }));

  const fakeTranslator = createFakeTranslatorFixture();
  const app = createApp({
    libraryRoot,
    indexPath,
    thumbnailDir,
    userStatePath: path.join(stateRoot, "user-state.json"),
    distDir: path.join(tempRoot, "missing-dist"),
    translatorCommand: "/fake/translator",
    translatorRunner: "/fake/runner",
    translationWorkspaceRoot: "/fake/workspace",
    startWatcher: false,
    createTranslationManagerFn: (options) => createTranslationManager({
      ...options,
      execFileFn: fakeTranslator.execFileFn,
      spawnFn: fakeTranslator.spawnFn,
      pollIntervalMs: 10
    })
  });
  const { server, baseUrl } = await listen(app);
  const sse = createSseClient(`${baseUrl}/api/events`);
  t.after(async () => {
    await app.locals.closeResources().catch(() => {});
    await sse.close();
    if (server.listening) await closeServer(server);
    await fs.rm(tempRoot, { recursive: true, force: true });
  });

  await app.locals.translationStartup;
  await sse.open();
  assert.deepEqual((await sse.waitFor("connected")).payload, { ok: true });

  const ready = videos.find((video) => video.fileName === "ready.mp4");
  const translated = videos.find((video) => video.fileName === "translated.mp4");
  const unsupported = videos.find((video) => video.fileName === "unsupported.mkv");
  const translateResponse = await fetch(`${baseUrl}/api/batch/translate`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ ids: [translated.id, unsupported.id, ready.id] })
  });

  assert.equal(translateResponse.status, 200);
  assert.deepEqual(await translateResponse.json(), {
    ok: true,
    queued: [ready.id],
    skippedTranslated: [translated.id],
    skippedUnsupported: [unsupported.id],
    skippedDuplicate: []
  });
  assert.deepEqual(
    (await sse.waitFor("translation:update", (payload) => (
      payload.inputPath === ready.absolutePath && payload.status === "queued"
    ))).payload,
    { inputPath: ready.absolutePath, status: "queued" }
  );
  assert.deepEqual(
    (await sse.waitFor("translation:runtime")).payload,
    {
      action: "reused",
      model: "qwen3.8-27b-local",
      baseUrl: "http://127.0.0.1:18081/v1"
    }
  );

  let stateResponse = await fetch(`${baseUrl}/api/state`);
  assert.equal(stateResponse.status, 200);
  let state = await stateResponse.json();
  assert.equal(state.videos.find((video) => video.id === ready.id).translationStatus, "queued");
  assert.equal(state.videos.find((video) => video.id === translated.id).translationStatus, "translated");
  assert.equal(state.videos.find((video) => video.id === unsupported.id).translationStatus, "unsupported");

  fakeTranslator.markRunning(ready.absolutePath);
  assert.deepEqual(
    (await sse.waitFor("translation:update", (payload) => (
      payload.inputPath === ready.absolutePath && payload.status === "translating"
    ))).payload,
    { inputPath: ready.absolutePath, status: "translating" }
  );
  stateResponse = await fetch(`${baseUrl}/api/state`);
  state = await stateResponse.json();
  assert.equal(state.videos.find((video) => video.id === ready.id).translationStatus, "translating");

  await fs.writeFile(path.join(libraryRoot, "ready.srt"), "generated subtitle");
  fakeTranslator.markSucceeded(ready.absolutePath);
  await sse.waitFor("translation:update", (payload) => payload.inputPath === ready.absolutePath && payload.status === null);
  const scanResponse = await fetch(`${baseUrl}/api/scan`, { method: "POST" });
  assert.equal(scanResponse.status, 200);
  await sse.waitFor("scan:complete", (payload) => payload.reason === "manual");
  stateResponse = await fetch(`${baseUrl}/api/state`);
  state = await stateResponse.json();
  assert.equal(state.videos.find((video) => video.id === ready.id).translationStatus, "translated");
  assert.equal(await fs.readFile(path.join(libraryRoot, "ready.srt"), "utf8"), "generated subtitle");
  assert.equal(await fs.readFile(path.join(libraryRoot, "translated.srt"), "utf8"), "existing subtitle");

  const retranslateResponse = await fetch(`${baseUrl}/api/batch/translate`, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify({ ids: [translated.id], retranslate: true })
  });
  assert.equal(retranslateResponse.status, 200);
  assert.deepEqual((await retranslateResponse.json()).queued, [translated.id]);
  state = await (await fetch(`${baseUrl}/api/state`)).json();
  assert.equal(state.videos.find((video) => video.id === translated.id).translationStatus, "queued");
  assert.equal(await fs.readFile(path.join(libraryRoot, "translated.srt"), "utf8"), "existing subtitle");

  assert.equal(fakeTranslator.drainChildren.length, 1);
  const [drainChild] = fakeTranslator.drainChildren;
  await app.locals.closeResources();
  assert.equal(drainChild.terminationSignal, "SIGTERM");
  assert.equal(drainChild.signalCode, "SIGTERM");
});
