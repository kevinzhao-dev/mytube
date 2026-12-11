import test, { mock } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { createBatchTranslateHandler } from "../src/server/translationApi.mjs";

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

async function createFixture() {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-translation-api-"));
  const indexPath = path.join(libraryRoot, "index.json");
  const videos = [
    {
      id: "ready",
      absolutePath: path.join(libraryRoot, "ready.mp4"),
      relativePath: "ready.mp4",
      parentDir: ".",
      fileName: "ready.mp4",
      translationEligible: true,
      hasSubtitle: false
    },
    {
      id: "translated",
      absolutePath: path.join(libraryRoot, "translated.mp4"),
      relativePath: "translated.mp4",
      parentDir: ".",
      fileName: "translated.mp4",
      translationEligible: true,
      hasSubtitle: false
    },
    {
      id: "unsupported",
      absolutePath: path.join(libraryRoot, "unsupported.mkv"),
      relativePath: "unsupported.mkv",
      parentDir: ".",
      fileName: "unsupported.mkv",
      translationEligible: true,
      hasSubtitle: false
    }
  ];
  await Promise.all(videos.map((video) => fs.writeFile(video.absolutePath, "video")));
  await fs.writeFile(path.join(libraryRoot, "translated.srt"), "existing subtitle");
  await fs.writeFile(indexPath, JSON.stringify({ libraryRoot, videos, folders: [] }));
  return { libraryRoot, indexPath, videos };
}

test("batch translate queues only eligible videos after re-reading subtitle truth", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const submitPaths = mock.fn(async (paths) => ({
    queuedPaths: paths,
    duplicatePaths: [],
    failures: []
  }));
  const handler = createBatchTranslateHandler({ indexPath, libraryRoot, submitPaths });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready", "translated", "unsupported"] } }, response);

  assert.equal(response.statusCode, 200);
  assert.deepEqual(response.body, {
    ok: true,
    queued: ["ready"],
    skippedTranslated: ["translated"],
    skippedUnsupported: ["unsupported"],
    skippedDuplicate: []
  });
  assert.deepEqual(submitPaths.mock.calls[0].arguments[0], [videos[0].absolutePath]);
  const [{ logicalInputPath, canonicalInputPath, policy }] =
    submitPaths.mock.calls[0].arguments[1].containmentContracts;
  assert.equal(logicalInputPath, videos[0].absolutePath);
  assert.equal(canonicalInputPath, await fs.realpath(videos[0].absolutePath));
  assert.equal(policy, "canonical-v1");
});

test("batch translate rejects an empty normalized ID list", async () => {
  const { libraryRoot, indexPath } = await createFixture();
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => assert.fail("empty request must not submit")
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["", "   ", null] } }, response);

  assert.equal(response.statusCode, 400);
  assert.match(response.body.error, /At least one video ID is required/);
});

test("retranslate submits existing subtitles without removing them and preserves containment", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const submitPaths = mock.fn(async (paths, options) => {
    assert.equal(options.retranslate, true);
    assert.equal(options.containmentContracts.length, 1);
    assert.equal(await fs.readFile(path.join(libraryRoot, "translated.srt"), "utf8"), "existing subtitle");
    return { queuedPaths: paths, duplicatePaths: [], failures: [] };
  });
  const response = jsonResponse();
  await createBatchTranslateHandler({ libraryRoot, indexPath, submitPaths })(
    { body: { ids: ["translated", "unsupported"], retranslate: true } }, response
  );
  assert.deepEqual(submitPaths.mock.calls[0].arguments[0], [videos[1].absolutePath]);
  assert.deepEqual(response.body.queued, ["translated"]);
  assert.deepEqual(response.body.skippedTranslated, []);
  assert.deepEqual(response.body.skippedUnsupported, ["unsupported"]);
});

test("batch translate deduplicates IDs while preserving request order", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const submitted = [];
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async (paths) => {
      submitted.push(...paths);
      return { queuedPaths: paths, duplicatePaths: [], failures: [] };
    }
  });
  const response = jsonResponse();

  await handler({ body: { ids: [" ready ", "ready", "ready"] } }, response);

  assert.deepEqual(submitted, [videos[0].absolutePath]);
  assert.deepEqual(response.body.queued, ["ready"]);
});

test("batch translate rejects missing IDs before submitting any paths", async () => {
  const { libraryRoot, indexPath } = await createFixture();
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => assert.fail("missing ID must prevent submission")
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready", "missing"] } }, response);

  assert.equal(response.statusCode, 404);
  assert.deepEqual(response.body.missingIds, ["missing"]);
});

test("batch translate rejects indexed root escapes before preflight or submission", async () => {
  const { libraryRoot, indexPath } = await createFixture();
  const outsideRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-translation-outside-"));
  const outsidePath = path.join(outsideRoot, "escape.mp4");
  await fs.writeFile(outsidePath, "video");
  await fs.writeFile(indexPath, JSON.stringify({
    libraryRoot,
    videos: [{
      id: "escape",
      absolutePath: outsidePath,
      relativePath: "../escape.mp4",
      parentDir: ".",
      fileName: "escape.mp4",
      translationEligible: true,
      hasSubtitle: false
    }],
    folders: []
  }));
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => assert.fail("root escape must not submit")
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["escape"] } }, response);

  assert.equal(response.statusCode, 400);
  assert.equal(response.body.id, "escape");
  assert.match(response.body.error, /outside the active library root/);
});

test("batch translate does not submit an indexed path whose video file moved before its reservation", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  await fs.rename(videos[0].absolutePath, path.join(libraryRoot, "moved.mp4"));
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => assert.fail("stale moved path must not be submitted")
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready"] } }, response);

  assert.equal(response.statusCode, 409);
  assert.equal(response.body.id, "ready");
  assert.match(response.body.error, /changed or moved/);
});

test("batch translate rejects a symlink swap after indexing from inside its path reservation", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const outsideRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-translation-swap-"));
  const outsideInput = path.join(outsideRoot, "outside.mp4");
  await fs.writeFile(outsideInput, "outside");
  let submitted = false;
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => {
      submitted = true;
      return { queuedPaths: [videos[0].absolutePath], duplicatePaths: [], failures: [] };
    },
    withPathReservations: async (_reservations, operation) => {
      await fs.unlink(videos[0].absolutePath);
      await fs.symlink(outsideInput, videos[0].absolutePath);
      return operation();
    }
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready"] } }, response);

  assert.equal(response.statusCode, 400);
  assert.equal(response.body.category, "input_outside_library");
  assert.equal(response.body.id, "ready");
  assert.equal(submitted, false);
});

test("batch translate reports preflight errors with zero queue mutations", async () => {
  const { libraryRoot, indexPath } = await createFixture();
  const queueMutations = [];
  const preflightError = new Error("Translator preflight failed: llama_model is missing");
  preflightError.preflightErrors = [{
    name: "llama_model",
    path: "/missing/model.gguf",
    message: "regular file is required"
  }];
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => {
      assert.deepEqual(queueMutations, []);
      throw preflightError;
    }
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready"] } }, response);

  assert.equal(response.statusCode, 503);
  assert.match(response.body.error, /llama_model is missing/);
  assert.deepEqual(response.body.preflightErrors, preflightError.preflightErrors);
  assert.deepEqual(queueMutations, []);
});

test("batch translate maps active queue duplicates back to video IDs", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => ({
      queuedPaths: [],
      duplicatePaths: [videos[0].absolutePath],
      failures: []
    })
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready"] } }, response);

  assert.deepEqual(response.body.queued, []);
  assert.deepEqual(response.body.skippedDuplicate, ["ready"]);
});

test("batch translate reports queued IDs and per-item submission failures", async () => {
  const { libraryRoot, indexPath, videos } = await createFixture();
  const secondPath = path.join(libraryRoot, "second.mp4");
  await fs.writeFile(secondPath, "video");
  const index = JSON.parse(await fs.readFile(indexPath, "utf8"));
  index.videos.push({
    id: "second",
    absolutePath: secondPath,
    relativePath: "second.mp4",
    parentDir: ".",
    fileName: "second.mp4",
    translationEligible: true,
    hasSubtitle: false
  });
  await fs.writeFile(indexPath, JSON.stringify(index));
  const handler = createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: async () => ({
      queuedPaths: [videos[0].absolutePath],
      duplicatePaths: [],
      failures: [{ path: secondPath, error: "queue database is unavailable" }]
    })
  });
  const response = jsonResponse();

  await handler({ body: { ids: ["ready", "second"] } }, response);

  assert.equal(response.statusCode, 200);
  assert.equal(response.body.ok, false);
  assert.deepEqual(response.body.queued, ["ready"]);
  assert.deepEqual(response.body.failures, [{ id: "second", error: "queue database is unavailable" }]);
});
