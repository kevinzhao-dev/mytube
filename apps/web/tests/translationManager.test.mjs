import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { EventEmitter } from "node:events";
import { PassThrough } from "node:stream";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import test from "node:test";

import { captureLibraryContainment } from "../src/server/filesystemContainment.mjs";
import { createTranslationManager } from "../src/server/translationManager.mjs";

const translatorCommand = "/fake/video-translator";
const translatorRunner = "/fake/run.sh";
const translationWorkspaceRoot = "/fake/workspace";

function fakeChild() {
  const child = new EventEmitter();
  child.stdout = new PassThrough();
  child.stderr = new PassThrough();
  child.killSignals = [];
  child.kill = (signal) => {
    child.killSignals.push(signal);
    return true;
  };
  return child;
}

function managerOptions(overrides = {}) {
  return {
    translatorCommand,
    translatorRunner,
    translationWorkspaceRoot,
    execFileFn: async () => {
      throw new Error("unexpected command");
    },
    spawnFn: () => {
      throw new Error("unexpected spawn");
    },
    setIntervalFn: () => ({ fakeTimer: true }),
    clearIntervalFn: () => {},
    ...overrides
  };
}

function queueTask(jobId, overrides = {}) {
  return {
    id: jobId,
    jobId,
    stage: "whole",
    status: "queued",
    workerId: "",
    attempt: 0,
    availableAtMs: 0,
    leasedUntilMs: 0,
    leaseGeneration: 0,
    error: "",
    ...overrides
  };
}

function queuedJob(inputPath, id = 1) {
  return {
    id,
    inputPath,
    canonicalInputPath: inputPath,
    containmentPolicy: "",
    translatorEndpointPolicy: "managed",
    workspaceRoot: translationWorkspaceRoot,
    mode: "whole",
    status: "queued",
    disposition: "",
    tasks: [queueTask(id)]
  };
}

function flushEvents() {
  return new Promise((resolve) => setImmediate(resolve));
}

function settleWithin(promise, timeoutMs = 500) {
  return Promise.race([
    promise.then(
      (value) => ({ status: "fulfilled", value }),
      (reason) => ({ status: "rejected", reason })
    ),
    new Promise((resolve) => {
      const timer = setTimeout(() => resolve({ status: "deadline" }), timeoutMs);
      timer.unref?.();
    })
  ]);
}

async function waitForFile(filePath, timeoutMs = 2000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      await fs.access(filePath);
      return;
    } catch {
      await new Promise((resolve) => setTimeout(resolve, 5));
    }
  }
  throw new Error(`Timed out waiting for ${filePath}`);
}

function processExists(pid) {
  if (!Number.isInteger(pid) || pid <= 1) {
    throw new Error(`Refusing to inspect unsafe process id ${pid}`);
  }
  try {
    process.kill(pid, 0);
    return true;
  } catch (error) {
    if (error.code === "ESRCH") return false;
    throw error;
  }
}

async function waitForProcessExit(pid, timeoutMs = 2000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if (!processExists(pid)) return true;
    await new Promise((resolve) => setTimeout(resolve, 5));
  }
  return !processExists(pid);
}

test("decorateVideos exposes active retranslation even when an old subtitle exists", () => {
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: {
      jobs: [{
        ...queuedJob("/library/done.mp4"),
        status: "running",
        tasks: [queueTask(1, { status: "running" })]
      }]
    }
  }));

  const videos = manager.decorateVideos([
    {
      absolutePath: "/library/unsupported.mkv",
      translationEligible: false,
      hasSubtitle: true
    },
    {
      absolutePath: "/library/done.mp4",
      translationEligible: true,
      hasSubtitle: true
    }
  ]);

  assert.equal(videos[0].translationStatus, "unsupported");
  assert.equal(videos[1].translationStatus, "translating");
});

test("decorateVideos maps active, newest failed, and idle eligible paths", () => {
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: {
      jobs: [
        queuedJob("/library/queued.mp4", 1),
        {
          ...queuedJob("/library/running.mp4", 2),
          status: "running",
          tasks: [queueTask(2, { status: "running" })]
        },
        {
          ...queuedJob("/library/failed.mp4", 3),
          status: "running",
          tasks: [queueTask(3, { status: "running" })]
        },
        {
          ...queuedJob("/library/failed.mp4", 4),
          status: "failed",
          tasks: [queueTask(4, { status: "failed", error: "model failed" })]
        },
        {
          ...queuedJob("/library/stage-job.mp4", 5),
          mode: "stage"
        }
      ]
    }
  }));

  const videos = manager.decorateVideos([
    { absolutePath: "/library/queued.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/running.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/failed.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/stage-job.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/idle.mp4", translationEligible: true, hasSubtitle: false }
  ]);

  assert.deepEqual(
    videos.map((video) => video.translationStatus),
    ["queued", "translating", "failed", null, null]
  );
});

test("failed retranslation reports failure while keeping the existing subtitle usable", () => {
  const manager = createTranslationManager(managerOptions({ initialSnapshot: { jobs: [{
    ...queuedJob("/library/done.mp4"), status: "failed",
    tasks: [queueTask(1, { status: "failed", error: "translator unavailable" })]
  }] } }));
  const [video] = manager.decorateVideos([{ absolutePath: "/library/done.mp4", translationEligible: true, hasSubtitle: true }]);
  assert.equal(video.translationStatus, "translated");
  assert.match(video.translationError, /failed.*subtitles were kept/);
});

test("snapshot is a deeply immutable copy of queue status", () => {
  const initialSnapshot = { jobs: [queuedJob("/library/queued.mp4")] };
  const manager = createTranslationManager(managerOptions({ initialSnapshot }));

  initialSnapshot.jobs[0].status = "failed";
  const snapshot = manager.snapshot();

  assert.equal(snapshot.jobs[0].status, "queued");
  assert.equal(Object.isFrozen(snapshot), true);
  assert.equal(Object.isFrozen(snapshot.jobs), true);
  assert.equal(Object.isFrozen(snapshot.jobs[0]), true);
  assert.equal(Object.isFrozen(snapshot.jobs[0].tasks), true);
  assert.throws(() => {
    snapshot.jobs[0].tasks.push({ status: "running" });
  }, TypeError);
});

test("queue status aggregate configuration cannot exceed the hard safety bound", () => {
  assert.throws(
    () => createTranslationManager(managerOptions({ statusMaxJobs: 10_001 })),
    /aggregate limit.*1.*10,?000/i
  );
  assert.throws(
    () => createTranslationManager(managerOptions({ statusMaxJobs: Number.MAX_VALUE })),
    /aggregate limit.*1.*10,?000/i
  );
});

test("refresh validates JSON, replaces the immutable snapshot, and publishes changed path states", async () => {
  const calls = [];
  const events = [];
  const manager = createTranslationManager(managerOptions({
    commandTimeoutMs: 321,
    commandMaxBuffer: 654,
    initialSnapshot: { jobs: [queuedJob("/library/changed.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async (command, args, options) => {
      calls.push({ command, args, options });
      return {
        stdout: JSON.stringify({
          jobs: [{
            ...queuedJob("/library/changed.mp4"),
            status: "running",
            tasks: [queueTask(1, { status: "running" })]
          }],
          nextCursor: null
        })
      };
    }
  }));

  const refreshed = await manager.refresh();

  assert.equal(refreshed, manager.snapshot());
  assert.equal(Object.isFrozen(refreshed.jobs[0].tasks[0]), true);
  assert.deepEqual(calls[0].args, ["queue-status", "--json", "--page-size", "100"]);
  assert.equal(calls[0].command, translatorCommand);
  assert.equal(calls[0].options.env.VIDEO_TRANSLATOR_BIN, translatorCommand);
  assert.equal(calls[0].options.timeout, 321);
  assert.equal(calls[0].options.maxBuffer, 654);
  assert.equal(calls[0].options.killSignal, "SIGKILL");
  assert.equal(
    calls[0].options.env.VIDEO_TRANSLATOR_WORKSPACE_ROOT,
    translationWorkspaceRoot
  );
  assert.deepEqual(events, [{
    type: "translation:update",
    payload: { inputPath: "/library/changed.mp4", status: "translating" }
  }]);
});

test("refresh merges bounded status pages before preserving newest path semantics", async () => {
  const calls = [];
  const manager = createTranslationManager(managerOptions({
    statusPageSize: 2,
    statusMaxJobs: 5,
    commandMaxBuffer: 777,
    execFileFn: async (command, args, options) => {
      calls.push({ command, args, options });
      if (!args.includes("--cursor")) {
        return {
          stdout: JSON.stringify({
            jobs: [
              queuedJob("/library/queued.mp4", 1),
              {
                ...queuedJob("/library/newest-wins.mp4", 2),
                status: "running",
                tasks: [queueTask(2, { status: "running" })]
              }
            ],
            nextCursor: "v1:9:2"
          })
        };
      }
      return {
        stdout: JSON.stringify({
          jobs: [
            {
              ...queuedJob("/library/running.mp4", 3),
              status: "running",
              tasks: [queueTask(3, { status: "running" })]
            },
            {
              ...queuedJob("/library/newest-wins.mp4", 5),
              status: "failed",
              tasks: [queueTask(5, { status: "failed", error: "latest failed" })]
            }
          ],
          nextCursor: null
        })
      };
    }
  }));

  const snapshot = await manager.refresh();

  assert.deepEqual(snapshot.jobs.map(({ id }) => id), [1, 2, 3, 5]);
  assert.deepEqual(calls.map(({ args }) => args), [
    ["queue-status", "--json", "--page-size", "2"],
    ["queue-status", "--json", "--page-size", "2", "--cursor", "v1:9:2"]
  ]);
  assert.deepEqual(calls.map(({ options }) => options.maxBuffer), [777, 777]);
  const decorated = manager.decorateVideos([
    { absolutePath: "/library/queued.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/running.mp4", translationEligible: true, hasSubtitle: false },
    { absolutePath: "/library/newest-wins.mp4", translationEligible: true, hasSubtitle: false }
  ]);
  assert.deepEqual(
    decorated.map(({ translationStatus }) => translationStatus),
    ["queued", "translating", "failed"]
  );
});

test("refresh rejects unsafe pagination without replacing its previous cache", async () => {
  const cases = [
    {
      name: "aggregate overflow",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1), queuedJob("/library/b.mp4", 2)], nextCursor: "v1:9:2" },
        { jobs: [queuedJob("/library/c.mp4", 3), queuedJob("/library/d.mp4", 4)], nextCursor: null }
      ],
      error: /exceeded its 3-job aggregate limit/i
    },
    {
      name: "continuation at the exact aggregate bound",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1), queuedJob("/library/b.mp4", 2)], nextCursor: "v1:9:2" },
        { jobs: [queuedJob("/library/c.mp4", 3)], nextCursor: "v1:9:3" }
      ],
      error: /exceeded its 3-job aggregate limit/i
    },
    {
      name: "repeated cursor",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)], nextCursor: "v1:9:1" },
        { jobs: [queuedJob("/library/b.mp4", 2)], nextCursor: "v1:9:1" }
      ],
      error: /repeated.*cursor/i
    },
    {
      name: "malformed cursor",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)], nextCursor: "not-a-cursor" }
      ],
      error: /invalid.*cursor/i
    },
    {
      name: "missing cursor field",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)] }
      ],
      error: /must include.*nextCursor/i
    },
    {
      name: "unsafe job ID",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", Number.MAX_SAFE_INTEGER + 1)], nextCursor: null }
      ],
      error: /safe positive integer job id/i
    },
    {
      name: "zero job ID",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 0)], nextCursor: null }
      ],
      error: /safe positive integer job id/i
    },
    {
      name: "duplicate job IDs within a page",
      responses: [
        {
          jobs: [queuedJob("/library/a.mp4", 1), queuedJob("/library/b.mp4", 1)],
          nextCursor: null
        }
      ],
      error: /strictly ascending job ids/i
    },
    {
      name: "descending job IDs within a page",
      responses: [
        {
          jobs: [queuedJob("/library/b.mp4", 2), queuedJob("/library/a.mp4", 1)],
          nextCursor: null
        }
      ],
      error: /strictly ascending job ids/i
    },
    {
      name: "duplicate job ID across pages",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)], nextCursor: "v1:9:1" },
        { jobs: [queuedJob("/library/a-again.mp4", 1)], nextCursor: null }
      ],
      error: /strictly ascending job ids/i
    },
    {
      name: "job beyond cursor high-watermark",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)], nextCursor: "v1:3:1" },
        { jobs: [queuedJob("/library/post-snapshot.mp4", 4)], nextCursor: null }
      ],
      error: /exceeds.*high-watermark/i
    },
    {
      name: "cursor skips past last page job",
      responses: [
        {
          jobs: [queuedJob("/library/a.mp4", 1), queuedJob("/library/b.mp4", 2)],
          nextCursor: "v1:9:3"
        }
      ],
      error: /cursor.*last.*job id/i
    },
    {
      name: "changed cursor high-watermark",
      responses: [
        { jobs: [queuedJob("/library/a.mp4", 1)], nextCursor: "v1:9:1" },
        { jobs: [queuedJob("/library/b.mp4", 2)], nextCursor: "v1:10:2" }
      ],
      error: /changed.*high-watermark/i
    }
  ];

  for (const fixture of cases) {
    let call = 0;
    const events = [];
    const manager = createTranslationManager(managerOptions({
      statusPageSize: 2,
      statusMaxJobs: 3,
      initialSnapshot: { jobs: [queuedJob(`/library/keep-${fixture.name}.mp4`, 50)] },
      eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
      execFileFn: async () => ({ stdout: JSON.stringify(fixture.responses[call++]) })
    }));

    await assert.rejects(manager.refresh(), fixture.error, fixture.name);
    assert.equal(manager.snapshot().jobs[0].id, 50, fixture.name);
    assert.deepEqual(events, [], fixture.name);
  }
});

test("refresh accepts exactly the aggregate bound when the final cursor is null", async () => {
  let call = 0;
  const responses = [
    { jobs: [queuedJob("/library/a.mp4", 1), queuedJob("/library/b.mp4", 2)], nextCursor: "v1:3:2" },
    { jobs: [queuedJob("/library/c.mp4", 3)], nextCursor: null }
  ];
  const manager = createTranslationManager(managerOptions({
    statusPageSize: 2,
    statusMaxJobs: 3,
    execFileFn: async () => ({ stdout: JSON.stringify(responses[call++]) })
  }));

  const snapshot = await manager.refresh();

  assert.deepEqual(snapshot.jobs.map(({ id }) => id), [1, 2, 3]);
});

test("refresh rejects malformed queue job and task schemas without replacing busy state", async () => {
  const invalidCases = [
    {
      name: "missing canonical input path",
      mutate(job) { delete job.canonicalInputPath; },
      error: /canonicalInputPath/
    },
    {
      name: "missing task availability time",
      mutate(job) { delete job.tasks[0].availableAtMs; },
      error: /availableAtMs/
    },
    {
      name: "wrong input path type",
      mutate(job) { job.inputPath = 42; },
      error: /inputPath/
    },
    {
      name: "wrong tasks type",
      mutate(job) { job.tasks = "not-an-array"; },
      error: /tasks/
    },
    {
      name: "wrong worker ID type",
      mutate(job) { job.tasks[0].workerId = null; },
      error: /workerId/
    },
    {
      name: "invalid job mode",
      mutate(job) { job.mode = "stage"; },
      error: /mode/
    },
    {
      name: "invalid job status",
      mutate(job) { job.status = "cancelled"; },
      error: /job status/
    },
    {
      name: "invalid containment policy",
      mutate(job) { job.containmentPolicy = "canonical-v2"; },
      error: /containmentPolicy/
    },
    {
      name: "missing translator endpoint policy",
      mutate(job) { delete job.translatorEndpointPolicy; },
      error: /translatorEndpointPolicy/
    },
    {
      name: "invalid translator endpoint policy",
      mutate(job) { job.translatorEndpointPolicy = "automatic"; },
      error: /translatorEndpointPolicy/
    },
    {
      name: "invalid task stage",
      mutate(job) { job.tasks[0].stage = "audio"; },
      error: /task stage/
    },
    {
      name: "invalid task status",
      mutate(job) { job.tasks[0].status = "cancelled"; },
      error: /task status/
    },
    {
      name: "mismatched task job ID",
      mutate(job) { job.tasks[0].jobId = job.id + 1; },
      error: /jobId.*match/i
    },
    {
      name: "empty task list",
      mutate(job) { job.tasks = []; },
      error: /nonempty tasks array/
    },
    {
      name: "unsafe task ID",
      mutate(job) { job.tasks[0].id = Number.MAX_SAFE_INTEGER + 1; },
      error: /task ID/
    },
    {
      name: "negative attempt",
      mutate(job) { job.tasks[0].attempt = -1; },
      error: /attempt/
    },
    {
      name: "negative leased time",
      mutate(job) { job.tasks[0].leasedUntilMs = -1; },
      error: /leasedUntilMs/
    },
    {
      name: "unsafe lease generation",
      mutate(job) { job.tasks[0].leaseGeneration = Number.MAX_SAFE_INTEGER + 1; },
      error: /leaseGeneration/
    },
    {
      name: "wrong disposition type",
      mutate(job) { job.disposition = null; },
      error: /disposition/
    },
    {
      name: "wrong task error type",
      mutate(job) { job.tasks[0].error = {}; },
      error: /error/
    }
  ];

  for (const fixture of invalidCases) {
    const malformedJob = queuedJob(`/library/malformed-${fixture.name}.mp4`, 1);
    fixture.mutate(malformedJob);
    const events = [];
    const priorJob = queuedJob(`/library/keep-${fixture.name}.mp4`, 50);
    const manager = createTranslationManager(managerOptions({
      initialSnapshot: { jobs: [priorJob] },
      eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
      execFileFn: async () => ({
        stdout: JSON.stringify({ jobs: [malformedJob], nextCursor: null })
      })
    }));
    const priorSnapshot = manager.snapshot();

    await assert.rejects(manager.refresh(), fixture.error, fixture.name);
    assert.equal(manager.snapshot(), priorSnapshot, fixture.name);
    assert.equal(manager.isBusyPath(priorJob.inputPath), true, fixture.name);
    assert.deepEqual(events, [], fixture.name);
  }
});

test("refresh accepts complete legacy and canonical-v1 whole-job schemas", async () => {
  const legacyJob = queuedJob("/library/legacy.mp4", 1);
  const strictJob = {
    ...queuedJob("/library-link/strict.mp4", 2),
    canonicalInputPath: "/library/strict.mp4",
    containmentPolicy: "canonical-v1",
    status: "running",
    tasks: [queueTask(2, {
      id: 7,
      status: "running",
      workerId: "strict-worker",
      attempt: 1,
      availableAtMs: 1_800_000_000_000,
      leasedUntilMs: 1_800_000_030_000,
      leaseGeneration: 1
    })]
  };
  const manager = createTranslationManager(managerOptions({
    execFileFn: async () => ({
      stdout: JSON.stringify({ jobs: [legacyJob, strictJob], nextCursor: null })
    })
  }));

  const snapshot = await manager.refresh();

  assert.deepEqual(snapshot.jobs, [legacyJob, strictJob]);
  assert.equal(manager.isBusyPath(legacyJob.inputPath), true);
  assert.equal(manager.isBusyPath(strictJob.inputPath), true);
});

test("a later page maxBuffer failure leaves the complete previous snapshot intact", async () => {
  let call = 0;
  const manager = createTranslationManager(managerOptions({
    statusPageSize: 1,
    commandMaxBuffer: 321,
    initialSnapshot: { jobs: [queuedJob("/library/keep.mp4", 50)] },
    execFileFn: async () => {
      call += 1;
      if (call === 1) {
        return {
          stdout: JSON.stringify({
            jobs: [queuedJob("/library/new.mp4", 1)],
            nextCursor: "v1:9:1"
          })
        };
      }
      const error = new Error("stdout maxBuffer exceeded");
      error.code = "ERR_CHILD_PROCESS_STDIO_MAXBUFFER";
      throw error;
    }
  }));

  await assert.rejects(manager.refresh(), /exceeded its 321-byte output limit/i);
  assert.deepEqual(manager.snapshot().jobs.map(({ id }) => id), [50]);
});

test("refresh rejects at its command deadline even when the exec adapter never settles", async () => {
  const manager = createTranslationManager(managerOptions({
    commandTimeoutMs: 20,
    commandKillWaitMs: 20,
    execFileFn: async () => new Promise(() => {})
  }));

  const outcome = await settleWithin(manager.refresh(), 250);

  assert.equal(outcome.status, "rejected");
  assert.match(outcome.reason.message, /queue-status --json.*timed out after 20 ms/i);
});

test("default owned command timeout kills a TERM-ignoring status group", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "translation-manager-command-timeout-"));
  const command = path.join(tempRoot, "term-ignoring-status.sh");
  const pidFile = path.join(tempRoot, "status.pid");
  await fs.writeFile(command, [
    "#!/bin/bash",
    `printf '%s\\n' \"$$\" > '${pidFile}'`,
    "trap '' TERM INT",
    "while :; do sleep 1; done",
    ""
  ].join("\n"));
  await fs.chmod(command, 0o700);
  t.after(async () => {
    try {
      const pid = Number((await fs.readFile(pidFile, "utf8")).trim());
      if (Number.isInteger(pid) && pid > 1) process.kill(pid, "SIGKILL");
    } catch {}
    await fs.rm(tempRoot, { recursive: true, force: true });
  });
  const manager = createTranslationManager(managerOptions({
    translatorCommand: command,
    commandTimeoutMs: 30,
    commandKillWaitMs: 50,
    execFileFn: undefined
  }));

  const outcome = await settleWithin(manager.refresh(), 500);

  assert.equal(outcome.status, "rejected");
  assert.match(outcome.reason.message, /queue-status --json.*timed out after 30 ms/i);
});

test("default owned command output limit kills the complete status group", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "translation-manager-command-output-"));
  const command = path.join(tempRoot, "excessive-status.sh");
  const descendant = path.join(tempRoot, "output-descendant.sh");
  const leaderPidFile = path.join(tempRoot, "status-leader.pid");
  const descendantPidFile = path.join(tempRoot, "status-descendant.pid");
  await fs.writeFile(descendant, [
    "#!/bin/bash",
    "trap '' TERM INT",
    "while :; do sleep 1; done",
    ""
  ].join("\n"));
  await fs.writeFile(command, [
    "#!/bin/bash",
    `printf '%s\\n' "$$" > '${leaderPidFile}'`,
    "trap '' TERM INT",
    `'${descendant}' &`,
    `printf '%s\\n' "$!" > '${descendantPidFile}'`,
    "while :; do printf '0123456789abcdef0123456789abcdef\\n'; done",
    ""
  ].join("\n"));
  await Promise.all([fs.chmod(command, 0o700), fs.chmod(descendant, 0o700)]);

  let leaderPid;
  let descendantPid;
  t.after(async () => {
    for (const pid of [descendantPid, leaderPid]) {
      if (Number.isInteger(pid) && pid > 1) {
        try { process.kill(pid, "SIGKILL"); } catch {}
      }
    }
    await fs.rm(tempRoot, { recursive: true, force: true });
  });

  const manager = createTranslationManager(managerOptions({
    translatorCommand: command,
    execFileFn: undefined,
    commandTimeoutMs: 1000,
    commandTermGraceMs: 20,
    commandKillWaitMs: 200,
    commandMaxBuffer: 128
  }));
  const outcome = await settleWithin(manager.refresh(), 1000);
  await Promise.all([waitForFile(leaderPidFile), waitForFile(descendantPidFile)]);
  leaderPid = Number((await fs.readFile(leaderPidFile, "utf8")).trim());
  descendantPid = Number((await fs.readFile(descendantPidFile, "utf8")).trim());

  assert.equal(outcome.status, "rejected");
  assert.match(outcome.reason.message, /exceeded its 128-byte output limit/i);
  assert.equal(await waitForProcessExit(leaderPid), true);
  assert.equal(await waitForProcessExit(descendantPid), true);
});

test("close waits for a timed-out submit group and leaves no TERM-ignoring descendant", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "translation-manager-submit-group-"));
  const runner = path.join(tempRoot, "submit-runner.sh");
  const descendant = path.join(tempRoot, "submit-descendant.sh");
  const statusCommand = path.join(tempRoot, "status.sh");
  const leaderPidFile = path.join(tempRoot, "submit-leader.pid");
  const descendantPidFile = path.join(tempRoot, "submit-descendant.pid");
  await fs.writeFile(descendant, [
    "#!/bin/bash",
    "trap '' TERM INT",
    "while :; do sleep 1; done",
    ""
  ].join("\n"));
  await fs.writeFile(runner, [
    "#!/bin/bash",
    "if [ \"$1\" = preflight ]; then",
    "  printf '{\"ok\":true,\"errors\":[]}\\n'",
    "  exit 0",
    "fi",
    `printf '%s\\n' "$$" > '${leaderPidFile}'`,
    "trap '' TERM INT",
    `'${descendant}' &`,
    `printf '%s\\n' "$!" > '${descendantPidFile}'`,
    "wait",
    ""
  ].join("\n"));
  await fs.writeFile(statusCommand, [
    "#!/bin/sh",
    "printf '{\"jobs\":[]}\\n'",
    ""
  ].join("\n"));
  await Promise.all([
    fs.chmod(runner, 0o700),
    fs.chmod(descendant, 0o700),
    fs.chmod(statusCommand, 0o700)
  ]);

  let leaderPid;
  let descendantPid;
  t.after(async () => {
    for (const pid of [descendantPid, leaderPid]) {
      if (Number.isInteger(pid) && pid > 1) {
        try { process.kill(pid, "SIGKILL"); } catch {}
      }
    }
    await fs.rm(tempRoot, { recursive: true, force: true });
  });

  const manager = createTranslationManager(managerOptions({
    translatorCommand: statusCommand,
    translatorRunner: runner,
    execFileFn: undefined,
    commandTimeoutMs: 1000,
    commandTermGraceMs: 30,
    commandKillWaitMs: 200
  }));
  const submission = manager.submitPaths(["/library/term-ignoring.mp4"]);
  const startOutcome = await Promise.race([
    Promise.all([waitForFile(leaderPidFile), waitForFile(descendantPidFile)])
      .then(() => ({ status: "started" })),
    submission.then(
      (value) => ({ status: "settled", value }),
      (reason) => ({ status: "rejected", reason })
    )
  ]);
  assert.deepEqual(startOutcome, { status: "started" });
  leaderPid = Number((await fs.readFile(leaderPidFile, "utf8")).trim());
  descendantPid = Number((await fs.readFile(descendantPidFile, "utf8")).trim());

  const [result, closeOutcome] = await Promise.all([
    submission,
    settleWithin(manager.close(), 2000)
  ]);

  assert.equal(closeOutcome.status, "fulfilled");
  assert.equal(result.queuedPaths.length, 0);
  assert.match(result.failures[0].error, /timed out after 1000 ms/i);
  assert.equal(await waitForProcessExit(leaderPid), true);
  assert.equal(await waitForProcessExit(descendantPid), true);
});

test("refresh rejects malformed top-level queue status without replacing the cache", async () => {
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/keep.mp4")] },
    execFileFn: async () => ({ stdout: "{\"notJobs\":[]}" })
  }));

  await assert.rejects(manager.refresh(), /jobs array/);
  assert.equal(manager.snapshot().jobs[0].inputPath, "/library/keep.mp4");
});

test("submitPaths preflights once, submits sequentially, categorizes active duplicates, and starts one drain", async () => {
  const calls = [];
  const children = [];
  const spawnCalls = [];
  let activeSubmissions = 0;
  let maxActiveSubmissions = 0;
  const status = {
    jobs: [
      queuedJob("/library/duplicate.mp4", 1),
      queuedJob("/library/first.mp4", 2),
      queuedJob("/library/second.mp4", 3)
    ]
  };
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/duplicate.mp4", 1)] },
    execFileFn: async (command, args, options) => {
      calls.push({ command, args, options });
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        activeSubmissions += 1;
        maxActiveSubmissions = Math.max(maxActiveSubmissions, activeSubmissions);
        await flushEvents();
        activeSubmissions -= 1;
        return { stdout: "queued" };
      }
      return { stdout: JSON.stringify({ ...status, nextCursor: null }) };
    },
    spawnFn: (command, args, options) => {
      spawnCalls.push({ command, args, options });
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  const result = await manager.submitPaths([
    "/library/duplicate.mp4",
    "/library/first.mp4",
    "/library/second.mp4"
  ]);

  assert.deepEqual(result, {
    queuedPaths: ["/library/first.mp4", "/library/second.mp4"],
    duplicatePaths: ["/library/duplicate.mp4"],
    failures: []
  });
  assert.equal(maxActiveSubmissions, 1);
  assert.deepEqual(
    calls.map(({ command, args }) => [command, args]),
    [
      [translatorRunner, ["preflight", "--json", "--plain"]],
      [translatorRunner, ["--queue-submit", "--queue-mode", "whole",
        "--translator-endpoint-policy", "managed", "/library/first.mp4"]],
      [translatorRunner, ["--queue-submit", "--queue-mode", "whole",
        "--translator-endpoint-policy", "managed", "/library/second.mp4"]],
      [translatorCommand, ["queue-status", "--json", "--page-size", "100"]]
    ]
  );
  assert.equal(children.length, 1);
  assert.equal(spawnCalls[0].command, translatorRunner);
  assert.equal(spawnCalls[0].args[0], "queue-drain");
  assert.equal(spawnCalls[0].args[1], "--worker-id");
  assert.match(spawnCalls[0].args[2], /^web-\d+-/);
  assert.equal(spawnCalls[0].args[3], "--plain");
  assert.equal(spawnCalls[0].args[4], "--json-events");
  assert.deepEqual(spawnCalls[0].options.stdio, ["ignore", "pipe", "pipe"]);
  assert.equal(spawnCalls[0].options.env.VIDEO_TRANSLATOR_BIN, translatorCommand);
  assert.equal(spawnCalls[0].options.detached, true);
  assert.equal(
    spawnCalls[0].options.env.VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS,
    "16"
  );
  assert.equal(
    spawnCalls[0].options.env.VIDEO_TRANSLATOR_WORKSPACE_ROOT,
    translationWorkspaceRoot
  );
});

test("retranslation forwards its flag and skips busy paths even with containment contracts", async () => {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-retranslate-manager-"));
  const inputPath = path.join(libraryRoot, "done.mp4");
  const busyPath = path.join(libraryRoot, "busy.mp4");
  await fs.writeFile(inputPath, "video");
  await fs.writeFile(busyPath, "video");
  const contracts = await Promise.all([inputPath, busyPath].map((inputPath) => captureLibraryContainment({ libraryRoot, inputPath })));
  const calls = [];
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob(busyPath)] },
    execFileFn: async (command, args) => {
      calls.push({ command, args });
      if (args[0] === "preflight") return { stdout: '{"ok":true,"errors":[]}' };
      if (command === translatorCommand) return { stdout: '{"jobs":[],"nextCursor":null}' };
      return { stdout: "queued" };
    }
  }));
  const result = await manager.submitPaths([busyPath, inputPath], { retranslate: true, containmentContracts: contracts });
  assert.deepEqual(result, { queuedPaths: [inputPath], duplicatePaths: [busyPath], failures: [] });
  const submissions = calls.filter(({ args }) => args[0] === "--queue-submit");
  assert.equal(submissions.length, 1);
  assert.ok(submissions[0].args.includes("--retranslate"));
  assert.ok(submissions[0].args.includes("--containment-policy"));
  assert.equal(submissions[0].args.at(-1), await fs.realpath(inputPath));
  await manager.close();
});

test("submitPaths revalidates and forwards a canonical-v1 contract without losing the logical UI path", async () => {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-containment-"));
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  await fs.writeFile(logicalInputPath, "video");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  const calls = [];
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      calls.push([command, args]);
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) return { stdout: "queued" };
      return {
        stdout: JSON.stringify({ jobs: [queuedJob(logicalInputPath)], nextCursor: null })
      };
    },
    spawnFn: fakeChild
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.deepEqual(result.queuedPaths, [logicalInputPath]);
  assert.deepEqual(calls[1], [translatorRunner, [
    "--queue-submit",
    "--queue-mode",
    "whole",
    "--translator-endpoint-policy",
    "managed",
    "--containment-policy",
    "canonical-v1",
    "--logical-input-path",
    logicalInputPath,
    "--permitted-library-root",
    contract.permittedLibraryRoot,
    "--permitted-library-root-device",
    contract.permittedLibraryRootDevice,
    "--permitted-library-root-inode",
    contract.permittedLibraryRootInode,
    "--input-device",
    contract.inputDevice,
    "--input-inode",
    contract.inputInode,
    contract.canonicalInputPath
  ]]);
  assert.equal(manager.decorateVideos([{
    absolutePath: logicalInputPath,
    translationEligible: true,
    hasSubtitle: false
  }])[0].translationStatus, "queued");
});

test("strict submit reaches QueueDb so an active legacy job reports a contract conflict", async () => {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-legacy-conflict-"));
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  await fs.writeFile(logicalInputPath, "video");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  const activeLegacyJob = queuedJob(logicalInputPath);
  let queueSubmissionCalls = 0;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [activeLegacyJob] },
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        queueSubmissionCalls += 1;
        const error = new Error("active queue job has an incompatible contract");
        error.stderr = "error: containment:job_contract_conflict: incompatible contract\n";
        throw error;
      }
      return { stdout: JSON.stringify({ jobs: [activeLegacyJob], nextCursor: null }) };
    },
    spawnFn: fakeChild
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.equal(queueSubmissionCalls, 1);
  assert.deepEqual(result.duplicatePaths, []);
  assert.equal(result.failures[0].category, "job_contract_conflict");
});

test("strict submit reaches QueueDb so a mismatched strict job reports a contract conflict", async () => {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-strict-conflict-"));
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  await fs.writeFile(logicalInputPath, "video");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  const activeMismatchedJob = {
    ...queuedJob(logicalInputPath),
    canonicalInputPath: contract.canonicalInputPath,
    containmentPolicy: contract.policy,
    inputInode: `${BigInt(contract.inputInode) + 1n}`
  };
  let queueSubmissionCalls = 0;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [activeMismatchedJob] },
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        queueSubmissionCalls += 1;
        const error = new Error("active queue job has an incompatible contract");
        error.stderr = "error: containment:job_contract_conflict: incompatible contract\n";
        throw error;
      }
      return { stdout: JSON.stringify({ jobs: [activeMismatchedJob], nextCursor: null }) };
    },
    spawnFn: fakeChild
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.equal(queueSubmissionCalls, 1);
  assert.deepEqual(result.duplicatePaths, []);
  assert.equal(result.failures[0].category, "job_contract_conflict");
});

test("strict submit confirms an identical active contract in QueueDb before reporting a duplicate", async () => {
  const libraryRoot = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-strict-duplicate-"));
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  await fs.writeFile(logicalInputPath, "video");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  const activeStrictJob = {
    ...queuedJob(logicalInputPath),
    canonicalInputPath: contract.canonicalInputPath,
    containmentPolicy: contract.policy
  };
  let queueSubmissionCalls = 0;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [activeStrictJob] },
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        queueSubmissionCalls += 1;
        return { stdout: "queued job 1 queued" };
      }
      return { stdout: JSON.stringify({ jobs: [activeStrictJob], nextCursor: null }) };
    },
    spawnFn: fakeChild
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.equal(queueSubmissionCalls, 1);
  assert.deepEqual(result.queuedPaths, []);
  assert.deepEqual(result.duplicatePaths, [logicalInputPath]);
  assert.deepEqual(result.failures, []);
});

test("submitPaths does not queue an input swapped after contract capture during preflight", async () => {
  const parent = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-swap-"));
  const libraryRoot = path.join(parent, "library");
  const outsideRoot = path.join(parent, "outside");
  await fs.mkdir(libraryRoot);
  await fs.mkdir(outsideRoot);
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  const outsideInputPath = path.join(outsideRoot, "clip.mp4");
  await fs.writeFile(logicalInputPath, "inside");
  await fs.writeFile(outsideInputPath, "outside");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  let queueSubmissions = 0;
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        await fs.unlink(logicalInputPath);
        await fs.symlink(outsideInputPath, logicalInputPath);
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        queueSubmissions += 1;
        return { stdout: "queued" };
      }
      return { stdout: JSON.stringify({ jobs: [], nextCursor: null }) };
    }
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.equal(queueSubmissions, 0);
  assert.deepEqual(result.queuedPaths, []);
  assert.deepEqual(result.failures, [{
    path: logicalInputPath,
    category: "input_outside_library",
    error: "Video path resolves outside the active library root."
  }]);
});

test("submitPaths never falls back to a legacy submission when a strict contract is missing", async () => {
  let queueSubmissions = 0;
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        queueSubmissions += 1;
        return { stdout: "queued" };
      }
      return { stdout: JSON.stringify({ jobs: [], nextCursor: null }) };
    }
  }));

  const result = await manager.submitPaths(
    ["/library/missing-contract.mp4"],
    { containmentContracts: [] }
  );

  assert.equal(queueSubmissions, 0);
  assert.deepEqual(result.failures, [{
    path: "/library/missing-contract.mp4",
    category: "input_changed",
    error: "Video changed or moved. Refresh the library and try again."
  }]);
});

test("submitPaths preserves a containment category rejected by the queue executable", async () => {
  const parent = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-manager-cli-race-"));
  const libraryRoot = path.join(parent, "library");
  const logicalInputPath = path.join(libraryRoot, "clip.mp4");
  await fs.mkdir(libraryRoot);
  await fs.writeFile(logicalInputPath, "video");
  const contract = await captureLibraryContainment({ libraryRoot, inputPath: logicalInputPath });
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        const error = new Error(
          "queue submission for /library/containment:input_outside_library:.mp4 failed"
        );
        error.stderr = "error: containment:input_changed: input identity no longer matches\n";
        throw error;
      }
      return { stdout: JSON.stringify({ jobs: [], nextCursor: null }) };
    }
  }));

  const result = await manager.submitPaths(
    [logicalInputPath],
    { containmentContracts: [contract] }
  );

  assert.equal(result.failures[0].category, "input_changed");
});

test("submitPaths does not infer containment from an arbitrary filename", async () => {
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        throw new Error(
          "queue submission for /library/containment:input_changed:.mp4 failed"
        );
      }
      return { stdout: JSON.stringify({ jobs: [], nextCursor: null }) };
    }
  }));

  const result = await manager.submitPaths([
    "/library/containment:input_changed:.mp4"
  ]);

  assert.equal(result.failures[0].category, undefined);
});

test("submitPaths reports per-path failures after preflight without rolling back successes", async () => {
  let statusReads = 0;
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner && args.at(-1) === "/library/bad.mp4") {
        throw new Error("queue database unavailable");
      }
      if (command === translatorRunner) {
        return { stdout: "queued" };
      }
      statusReads += 1;
      return { stdout: JSON.stringify({ jobs: [], nextCursor: null }) };
    }
  }));

  const result = await manager.submitPaths(["/library/good.mp4", "/library/bad.mp4"]);

  assert.deepEqual(result, {
    queuedPaths: ["/library/good.mp4"],
    duplicatePaths: [],
    failures: [{ path: "/library/bad.mp4", error: "queue database unavailable" }]
  });
  assert.equal(statusReads, 1);
});

test("overlapping submissions serialize so the later request categorizes the active path as duplicate", async () => {
  let releasePreflight;
  const preflightGate = new Promise((resolve) => {
    releasePreflight = resolve;
  });
  let preflightCalls = 0;
  let submissionCalls = 0;
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        preflightCalls += 1;
        await preflightGate;
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        submissionCalls += 1;
        return { stdout: "queued" };
      }
      return {
        stdout: JSON.stringify({
          jobs: [queuedJob("/library/same.mp4")],
          nextCursor: null
        })
      };
    },
    spawnFn: fakeChild
  }));

  const first = manager.submitPaths(["/library/same.mp4"]);
  const second = manager.submitPaths(["/library/same.mp4"]);
  releasePreflight();
  const [firstResult, secondResult] = await Promise.all([first, second]);

  assert.deepEqual(firstResult.queuedPaths, ["/library/same.mp4"]);
  assert.deepEqual(secondResult.duplicatePaths, ["/library/same.mp4"]);
  assert.equal(preflightCalls, 1);
  assert.equal(submissionCalls, 1);
});

test("preflight failure prevents every queue submission", async () => {
  const calls = [];
  const manager = createTranslationManager(managerOptions({
    execFileFn: async (command, args) => {
      calls.push([command, args]);
      const error = new Error("preflight failed");
      error.stdout = JSON.stringify({
        ok: false,
        errors: [{
          name: "llama_model",
          path: "/models/missing.gguf",
          message: "regular file not found"
        }]
      });
      throw error;
    }
  }));

  await assert.rejects(
    manager.submitPaths(["/library/one.mp4", "/library/two.mp4"]),
    /llama_model: regular file not found \(\/models\/missing\.gguf\)/
  );
  assert.deepEqual(calls, [[translatorRunner, ["preflight", "--json", "--plain"]]]);
});

test("a successful drain exit refreshes and starts exactly one replacement for newly queued work", async () => {
  const children = [];
  let statusReads = 0;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/first.mp4")] },
    execFileFn: async () => {
      statusReads += 1;
      return {
        stdout: JSON.stringify({
          jobs: [queuedJob("/library/next.mp4", 2)],
          nextCursor: null
        })
      };
    },
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await Promise.all([manager.reconcile(), manager.reconcile(), manager.reconcile()]);
  assert.equal(children.length, 1);

  children[0].emit("exit", 0, null);
  await flushEvents();
  await flushEvents();

  assert.equal(statusReads, 1);
  assert.equal(children.length, 2);
  await Promise.all([manager.reconcile(), manager.reconcile()]);
  assert.equal(children.length, 2);
});

test("successful exit reconciliation stays exclusive until an idle refresh completes", async () => {
  const events = [];
  const children = [];
  let releaseStatus;
  const deferredStatus = new Promise((resolve) => {
    releaseStatus = resolve;
  });
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async () => deferredStatus,
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].emit("exit", 0, null);
  await flushEvents();

  await manager.reconcile();
  const duplicateResult = await manager.submitPaths(["/library/work.mp4"]);
  const childrenBeforeRefresh = children.length;
  releaseStatus({ stdout: "{\"jobs\":[],\"nextCursor\":null}" });
  await flushEvents();
  await flushEvents();

  assert.deepEqual(duplicateResult.duplicatePaths, ["/library/work.mp4"]);
  assert.equal(childrenBeforeRefresh, 1);
  assert.equal(children.length, 1);
  assert.deepEqual(events.at(-1), { type: "translation:idle", payload: {} });
});

test("successful exit starts one legitimate replacement only after refreshed work is actionable", async () => {
  const events = [];
  const children = [];
  let releaseStatus;
  const deferredStatus = new Promise((resolve) => {
    releaseStatus = resolve;
  });
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/old.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async () => deferredStatus,
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].emit("exit", 0, null);
  await flushEvents();

  await manager.reconcile();
  const childrenBeforeRefresh = children.length;
  releaseStatus({
    stdout: JSON.stringify({
      jobs: [queuedJob("/library/next.mp4", 2)],
      nextCursor: null
    })
  });
  await flushEvents();
  await flushEvents();

  assert.equal(childrenBeforeRefresh, 1);
  assert.equal(children.length, 2);
  assert.equal(events.some(({ type }) => type === "translation:idle"), false);
});

test("a nonzero drain exit publishes once and latches retries until explicit submission", async () => {
  const events = [];
  const children = [];
  const queuedStatus = { jobs: [queuedJob("/library/queued.mp4")] };
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: queuedStatus,
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        return { stdout: "queued" };
      }
      return { stdout: JSON.stringify({ ...queuedStatus, nextCursor: null }) };
    },
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].emit("exit", 7, null);
  await flushEvents();

  await manager.reconcile();
  await manager.reconcile();
  assert.equal(children.length, 1);
  assert.deepEqual(events.filter(({ type }) => type === "translation:error"), [{
    type: "translation:error",
    payload: { message: "Translation runner exited with status 7." }
  }]);

  await manager.submitPaths(["/library/new.mp4"]);
  assert.equal(children.length, 2);
});

test("runner endpoint JSONL publishes the selected runtime without leaking candidate bodies", async () => {
  const events = [];
  const children = [];
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/queued.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    spawnFn: (command, args, options) => {
      assert.equal(command, translatorRunner);
      assert.deepEqual(args.slice(-2), ["--plain", "--json-events"]);
      assert.deepEqual(options.stdio, ["ignore", "pipe", "pipe"]);
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].stdout.write(
    "{\"type\":\"candidate-rejected\",\"port\":18080,"
      + "\"category\":\"incompatible_http\"}\n"
      + "{\"type\":\"endpoint\",\"action\":\"reused\","
      + "\"model\":\"qwen3.8-27b-local\","
      + "\"baseUrl\":\"http://127.0.0.1:18081/v1\"}\n"
  );
  await flushEvents();

  assert.deepEqual(events.filter(({ type }) => type === "translation:runtime"), [{
    type: "translation:runtime",
    payload: {
      action: "reused",
      model: "qwen3.8-27b-local",
      baseUrl: "http://127.0.0.1:18081/v1"
    }
  }]);
});

test("runner route JSONL publishes a remote route and rejects unsafe endpoint events", async () => {
  const events = [];
  const children = [];
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/queued.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].stdout.write(
    "{\"type\":\"route-rejected\",\"route\":\"gpu\","
      + "\"category\":\"transport_unavailable\"}\n"
      + "{\"type\":\"endpoint\",\"action\":\"remote\",\"model\":\"qwen38\","
      + "\"baseUrl\":\"http://dgx-spark:30000/v1\"}\n"
  );
  await flushEvents();
  assert.deepEqual(events.filter(({ type }) => type === "translation:runtime"), [{
    type: "translation:runtime",
    payload: { action: "remote", model: "qwen38", baseUrl: "http://dgx-spark:30000/v1" }
  }]);

  for (const [name, line, error] of [
    [
      "managed endpoint off loopback",
      "{\"type\":\"endpoint\",\"action\":\"reused\",\"model\":\"m\","
        + "\"baseUrl\":\"http://dgx-spark:30000/v1\"}\n",
      /loopback/
    ],
    [
      "remote endpoint with credentials",
      "{\"type\":\"endpoint\",\"action\":\"remote\",\"model\":\"m\","
        + "\"baseUrl\":\"http://user:secret@dgx-spark:30000/v1\"}\n",
      /without credentials/
    ],
    [
      "route with unsupported category",
      "{\"type\":\"route-rejected\",\"route\":\"gpu\",\"category\":\"startup_failed\"}\n",
      /route event category/
    ]
  ]) {
    const rejectedEvents = [];
    const child = fakeChild();
    const rejecting = createTranslationManager(managerOptions({
      initialSnapshot: { jobs: [queuedJob("/library/rejected.mp4")] },
      eventBroker: { publish: (type, payload) => rejectedEvents.push({ type, payload }) },
      spawnFn: () => child
    }));
    await rejecting.reconcile();
    child.stdout.write(line);
    await flushEvents();
    const errors = rejectedEvents.filter(({ type }) => type === "translation:error");
    assert.equal(errors.length, 1, name);
    assert.match(errors[0].payload.message, error, name);
    assert.equal(rejectedEvents.some(({ type }) => type === "translation:runtime"), false, name);
    child.emit("exit", 0, null);
    await flushEvents();
  }
});

test("runner structured error wins over status and bounded stderr fallback", async () => {
  const events = [];
  const child = fakeChild();
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/queued.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    spawnFn: () => child
  }));

  await manager.reconcile();
  child.stderr.write("bind failed on an unrelated service\n");
  child.stdout.write(
    "{\"type\":\"error\",\"category\":\"endpoint_range_exhausted\","
      + "\"message\":\"No compatible qwen3.8-27b-local endpoint found on ports 18080..18089\"}\n"
  );
  child.emit("exit", 1, null);
  await flushEvents();

  assert.deepEqual(events.filter(({ type }) => type === "translation:error"), [{
    type: "translation:error",
    payload: {
      message: "No compatible qwen3.8-27b-local endpoint found on ports 18080..18089"
    }
  }]);
});

test("malformed or oversized runner JSONL fails closed with bounded diagnostics", async () => {
  for (const fixture of [
    { name: "malformed", output: "not-json\n", error: /malformed JSON event/i },
    { name: "oversized", output: `${"x".repeat(65)}\n`, error: /stdout.*limit/i }
  ]) {
    const events = [];
    const child = fakeChild();
    const manager = createTranslationManager(managerOptions({
      initialSnapshot: { jobs: [queuedJob(`/library/${fixture.name}.mp4`)] },
      runnerStdoutMaxBytes: 64,
      eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
      spawnFn: () => child
    }));

    await manager.reconcile();
    child.stdout.write(fixture.output);
    await flushEvents();
    let errors = events.filter(({ type }) => type === "translation:error");
    assert.equal(errors.length, 1, `${fixture.name} should fail before child exit`);
    assert.match(errors[0].payload.message, fixture.error, fixture.name);
    assert.deepEqual(child.killSignals, ["SIGTERM"], fixture.name);
    child.emit("exit", 0, null);
    await flushEvents();
    errors = events.filter(({ type }) => type === "translation:error");
    assert.equal(errors.length, 1, fixture.name);
    assert.match(errors[0].payload.message, fixture.error, fixture.name);
    assert.equal(events.some(({ type }) => type === "translation:idle"), false, fixture.name);
  }
});

test("start clears a prior reconciliation error and resumes actionable whole jobs", async () => {
  const children = [];
  const queuedStatus = { jobs: [queuedJob("/library/resume.mp4")] };
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: queuedStatus,
    execFileFn: async () => ({
      stdout: JSON.stringify({ ...queuedStatus, nextCursor: null })
    }),
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));

  await manager.reconcile();
  children[0].emit("exit", 3, null);
  await flushEvents();
  await manager.reconcile();
  assert.equal(children.length, 1);

  await manager.start();
  assert.equal(children.length, 2);
});

test("an idle successful drain exit publishes idle instead of spawning", async () => {
  const events = [];
  const child = fakeChild();
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/done.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async () => ({ stdout: "{\"jobs\":[],\"nextCursor\":null}" }),
    spawnFn: () => child
  }));

  await manager.reconcile();
  child.emit("exit", 0, null);
  await flushEvents();
  await flushEvents();

  assert.deepEqual(events.at(-1), { type: "translation:idle", payload: {} });
});

test("polling exists only while a child or actionable cached job needs observation", async () => {
  const intervals = [];
  const cleared = [];
  const child = fakeChild();
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
    setIntervalFn: (callback, milliseconds) => {
      const timer = { callback, milliseconds };
      intervals.push(timer);
      return timer;
    },
    clearIntervalFn: (timer) => cleared.push(timer),
    execFileFn: async () => ({ stdout: "{\"jobs\":[],\"nextCursor\":null}" })
  }));

  await manager.reconcile();
  assert.equal(intervals.length, 1);

  child.emit("exit", 0, null);
  await flushEvents();
  await flushEvents();
  assert.deepEqual(cleared, [intervals[0]]);

  const idleIntervals = [];
  const idleManager = createTranslationManager(managerOptions({
    execFileFn: async () => ({ stdout: "{\"jobs\":[],\"nextCursor\":null}" }),
    setIntervalFn: (...args) => idleIntervals.push(args)
  }));
  await idleManager.start();
  assert.equal(idleIntervals.length, 0);
});

test("an overlapping poll cannot overwrite the drain exit reconciliation with stale state", async () => {
  const children = [];
  const intervals = [];
  let statusReads = 0;
  let resolveFirstStatus;
  const firstStatus = new Promise((resolve) => {
    resolveFirstStatus = resolve;
  });
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    execFileFn: async () => {
      statusReads += 1;
      if (statusReads === 1) {
        return firstStatus;
      }
      return { stdout: "{\"jobs\":[],\"nextCursor\":null}" };
    },
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    },
    setIntervalFn: (callback) => {
      intervals.push(callback);
      return { fakeTimer: true };
    }
  }));

  await manager.reconcile();
  intervals[0]();
  await flushEvents();
  children[0].emit("exit", 0, null);
  await flushEvents();

  resolveFirstStatus({
    stdout: JSON.stringify({
      jobs: [queuedJob("/library/work.mp4")],
      nextCursor: null
    })
  });
  await flushEvents();
  await flushEvents();
  await flushEvents();

  assert.equal(statusReads, 2);
  assert.equal(children.length, 1);
  assert.deepEqual(manager.snapshot(), { jobs: [] });
});

test("isBusyPath checks exact active inputs and recursive descendants with path boundaries", () => {
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: {
      jobs: [
        queuedJob("/library/folder/queued.mp4", 1),
        {
          ...queuedJob("/library/running.mp4", 2),
          status: "running",
          tasks: [queueTask(2, { status: "running" })]
        },
        {
          ...queuedJob("/library/failed.mp4", 3),
          status: "failed",
          tasks: [queueTask(3, { status: "failed" })]
        }
      ]
    }
  }));

  assert.equal(manager.isBusyPath("/library/folder/queued.mp4"), true);
  assert.equal(manager.isBusyPath("/library/folder"), false);
  assert.equal(manager.isBusyPath("/library/folder", { recursive: true }), true);
  assert.equal(manager.isBusyPath("/library/fold", { recursive: true }), false);
  assert.equal(manager.isBusyPath("/library/running.mp4"), true);
  assert.equal(manager.isBusyPath("/library/failed.mp4"), false);
});

test("close sends SIGTERM only to the owned child, waits for exit, and clears polling", async () => {
  const child = fakeChild();
  const timers = [];
  const cleared = [];
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
    setIntervalFn: (callback) => {
      const timer = { callback };
      timers.push(timer);
      return timer;
    },
    clearIntervalFn: (timer) => cleared.push(timer)
  }));
  await manager.reconcile();

  let closed = false;
  const closing = manager.close().then(() => {
    closed = true;
  });
  await flushEvents();

  assert.deepEqual(child.killSignals, ["SIGTERM"]);
  assert.equal(closed, false);
  assert.deepEqual(cleared, timers);

  child.emit("exit", null, "SIGTERM");
  await closing;
  assert.equal(closed, true);
  await manager.close();
  assert.deepEqual(child.killSignals, ["SIGTERM"]);
});

test("close rejects the queue runner's dedicated cleanup-failure status", async () => {
  const child = fakeChild();
  child.pid = 43208;
  let groupAlive = true;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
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
  }));
  await manager.reconcile();

  const outcome = await settleWithin(manager.close(), 250);

  assert.equal(outcome.status, "rejected");
  assert.match(outcome.reason.message, /cleanup failed with status 70/i);
});

test("close accepts the queue runner's documented graceful interrupt status", async () => {
  const child = fakeChild();
  child.pid = 43209;
  let groupAlive = true;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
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
        queueMicrotask(() => child.emit("exit", 130, null));
      }
      return true;
    }
  }));
  await manager.reconcile();

  const outcome = await settleWithin(manager.close(), 250);

  assert.equal(outcome.status, "fulfilled");
});

test("close waits for an in-flight command to settle before completing", async () => {
  let resolveStatus;
  const statusResult = new Promise((resolve) => {
    resolveStatus = resolve;
  });
  const manager = createTranslationManager(managerOptions({
    execFileFn: async () => statusResult,
    commandTimeoutMs: 100,
    commandKillWaitMs: 20
  }));
  const refreshing = manager.refresh();
  await flushEvents();

  const closing = manager.close();
  const earlyOutcome = await settleWithin(closing, 10);
  assert.equal(earlyOutcome.status, "deadline");

  resolveStatus({ stdout: "{\"jobs\":[],\"nextCursor\":null}" });
  await refreshing;
  const finalOutcome = await settleWithin(closing, 250);
  assert.equal(finalOutcome.status, "fulfilled");
});

test("closing stops a serialized batch after its active submission command settles", async () => {
  let releaseFirstSubmission;
  let markFirstSubmissionStarted;
  const firstSubmissionStarted = new Promise((resolve) => {
    markFirstSubmissionStarted = resolve;
  });
  const firstSubmissionGate = new Promise((resolve) => {
    releaseFirstSubmission = resolve;
  });
  const submittedPaths = [];
  let statusReads = 0;
  const manager = createTranslationManager(managerOptions({
    commandTimeoutMs: 100,
    commandKillWaitMs: 20,
    execFileFn: async (command, args) => {
      if (command === translatorRunner && args[0] === "preflight") {
        return { stdout: "{\"ok\":true,\"errors\":[]}" };
      }
      if (command === translatorRunner) {
        submittedPaths.push(args.at(-1));
        if (submittedPaths.length === 1) {
          markFirstSubmissionStarted();
          await firstSubmissionGate;
        }
        return { stdout: "queued" };
      }
      statusReads += 1;
      return { stdout: "{\"jobs\":[]}" };
    }
  }));
  const submission = manager.submitPaths(["/library/one.mp4", "/library/two.mp4"]);
  await firstSubmissionStarted;

  const closing = manager.close();
  releaseFirstSubmission();
  const [result, closeOutcome] = await Promise.all([
    submission,
    settleWithin(closing, 250)
  ]);

  assert.deepEqual(submittedPaths, ["/library/one.mp4"]);
  assert.equal(statusReads, 0);
  assert.deepEqual(result, {
    queuedPaths: ["/library/one.mp4"],
    duplicatePaths: [],
    failures: [{ path: "/library/two.mp4", error: "Translation manager is closing." }]
  });
  assert.equal(closeOutcome.status, "fulfilled");
});

test("close escalates from TERM to KILL for only the owned runner process group", async () => {
  const child = fakeChild();
  child.pid = 43210;
  let groupAlive = true;
  const signals = [];
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
    runnerTermGraceMs: 10,
    runnerKillWaitMs: 50,
    processKillFn: (target, signal) => {
      if (signal === 0) {
        if (groupAlive) return true;
        const error = new Error("no such group");
        error.code = "ESRCH";
        throw error;
      }
      signals.push([target, signal]);
      if (signal === "SIGKILL") {
        groupAlive = false;
        queueMicrotask(() => child.emit("exit", null, "SIGKILL"));
      }
      return true;
    }
  }));
  await manager.reconcile();

  const outcome = await settleWithin(manager.close(), 250);

  assert.equal(outcome.status, "fulfilled");
  assert.deepEqual(signals, [
    [-child.pid, "SIGTERM"],
    [-child.pid, "SIGKILL"]
  ]);
  assert.deepEqual(child.killSignals, []);
});

test("close rejects at its hard deadline when the owned runner never settles", async () => {
  const child = fakeChild();
  child.pid = 43211;
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child,
    runnerTermGraceMs: 10,
    runnerKillWaitMs: 20,
    processKillFn: (_target, signal) => {
      if (signal === 0) return true;
      return true;
    }
  }));
  await manager.reconcile();

  const outcome = await settleWithin(manager.close(), 250);

  assert.equal(outcome.status, "rejected");
  assert.match(outcome.reason.message, /did not stop within 30 ms/i);
});

test("close kills a TERM-ignoring runner and descendant in its isolated process group", async (t) => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "translation-manager-runner-group-"));
  const runner = path.join(tempRoot, "term-ignoring-runner.sh");
  const leaderPidFile = path.join(tempRoot, "leader.pid");
  const descendantPidFile = path.join(tempRoot, "descendant.pid");
  await fs.writeFile(runner, [
    "#!/bin/bash",
    `printf '%s\\n' \"$$\" > '${leaderPidFile}'`,
    "trap '' TERM INT",
    "(",
    "  trap '' TERM INT",
    "  while :; do sleep 1; done",
    ") &",
    `printf '%s\\n' \"$!\" > '${descendantPidFile}'`,
    "wait",
    ""
  ].join("\n"));
  await fs.chmod(runner, 0o700);
  let leaderPid;
  let descendantPid;
  t.after(async () => {
    if (Number.isInteger(leaderPid) && leaderPid > 1) {
      try { process.kill(-leaderPid, "SIGKILL"); } catch {}
    }
    await fs.rm(tempRoot, { recursive: true, force: true });
  });
  const manager = createTranslationManager(managerOptions({
    translatorRunner: runner,
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: (command, args, options) => spawn(command, args, { ...options, detached: true }),
    runnerTermGraceMs: 20,
    runnerKillWaitMs: 200
  }));
  await manager.reconcile();
  await Promise.all([waitForFile(leaderPidFile), waitForFile(descendantPidFile)]);
  leaderPid = Number((await fs.readFile(leaderPidFile, "utf8")).trim());
  descendantPid = Number((await fs.readFile(descendantPidFile, "utf8")).trim());

  const outcome = await settleWithin(manager.close(), 500);

  assert.equal(outcome.status, "fulfilled");
  assert.equal(await waitForProcessExit(leaderPid), true);
  assert.equal(await waitForProcessExit(descendantPid), true);
});

test("close settles when an owned child fails to spawn and closes without an exit event", async () => {
  const child = fakeChild();
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    spawnFn: () => child
  }));
  await manager.reconcile();

  const closing = manager.close().then(() => "closed");
  child.emit("error", new Error("spawn ENOENT"));
  child.emit("close", -2, null);

  const outcome = await Promise.race([
    closing,
    new Promise((resolve) => setTimeout(() => resolve("timed out"), 20))
  ]);
  assert.equal(outcome, "closed");
});

test("close during successful-exit refresh prevents later idle publication or replacement", async () => {
  const events = [];
  const children = [];
  let releaseStatus;
  const deferredStatus = new Promise((resolve) => {
    releaseStatus = resolve;
  });
  const manager = createTranslationManager(managerOptions({
    initialSnapshot: { jobs: [queuedJob("/library/work.mp4")] },
    eventBroker: { publish: (type, payload) => events.push({ type, payload }) },
    execFileFn: async () => deferredStatus,
    spawnFn: () => {
      const child = fakeChild();
      children.push(child);
      return child;
    }
  }));
  await manager.reconcile();
  children[0].emit("exit", 0, null);
  await flushEvents();

  const closing = manager.close();
  releaseStatus({ stdout: "{\"jobs\":[]}" });
  await closing;
  await flushEvents();
  await flushEvents();

  assert.deepEqual(children[0].killSignals, []);
  assert.equal(children.length, 1);
  assert.equal(events.some(({ type }) => type === "translation:idle"), false);
});
