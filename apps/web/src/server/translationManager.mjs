import { randomUUID } from "node:crypto";
import { spawn } from "node:child_process";
import path from "node:path";
import { StringDecoder } from "node:string_decoder";
import {
  revalidateLibraryContainment,
  TranslationContainmentError
} from "./filesystemContainment.mjs";

const ACTIVE_STATES = new Set(["queued", "translating"]);
const QUEUE_JOB_STATUSES = new Set(["queued", "running", "succeeded", "failed"]);
const QUEUE_TASK_STATUSES = new Set(["queued", "running", "succeeded", "failed"]);
const QUEUE_CONTAINMENT_POLICIES = new Set(["", "canonical-v1"]);
const QUEUE_TRANSLATOR_ENDPOINT_POLICIES = new Set(["pinned", "managed"]);
const RUNNER_CANDIDATE_CATEGORIES = new Set([
  "incompatible_http",
  "transport_unavailable",
  "startup_failed"
]);
const RUNNER_ROUTE_CATEGORIES = new Set([
  "incompatible_http",
  "transport_unavailable"
]);
const RUNNER_ENDPOINT_ACTIONS = new Set(["reused", "started", "remote"]);
const CONTAINMENT_CATEGORIES = new Set([
  "input_outside_library",
  "input_changed",
  "library_root_changed",
  "job_contract_conflict"
]);
export const DEFAULT_TRANSLATOR_COMMAND_TIMEOUT_MS = 10_000;
export const DEFAULT_TRANSLATOR_COMMAND_TERM_GRACE_MS = 250;
export const DEFAULT_TRANSLATOR_COMMAND_KILL_WAIT_MS = 1_000;
export const DEFAULT_TRANSLATOR_COMMAND_MAX_BUFFER = 1024 * 1024;
export const DEFAULT_QUEUE_STATUS_PAGE_SIZE = 100;
export const DEFAULT_QUEUE_STATUS_MAX_JOBS = 10_000;
export const DEFAULT_TRANSLATION_RUNNER_TERM_GRACE_MS = 16_000;
export const DEFAULT_TRANSLATION_RUNNER_KILL_WAIT_MS = 2_000;
export const DEFAULT_TRANSLATION_RUNNER_STDOUT_MAX_BYTES = 64 * 1024;
export const DEFAULT_TRANSLATION_RUNNER_STDERR_MAX_BYTES = 256 * 1024;
export const DEFAULT_TRANSLATION_RUNNER_MAX_EVENTS = 64;
export const TRANSLATION_RUNNER_CLEANUP_FAILURE_STATUS = 70;

function throwIfRunnerCleanupFailed(result) {
  if (result?.code === TRANSLATION_RUNNER_CLEANUP_FAILURE_STATUS) {
    throw new Error(
      `Translation runner cleanup failed with status ${TRANSLATION_RUNNER_CLEANUP_FAILURE_STATUS}.`
    );
  }
}

function deepFreeze(value) {
  if (value === null || typeof value !== "object" || Object.isFrozen(value)) {
    return value;
  }
  Object.freeze(value);
  for (const child of Object.values(value)) {
    deepFreeze(child);
  }
  return value;
}

function immutableSnapshot(value) {
  if (value === null || typeof value !== "object" || !Array.isArray(value.jobs)) {
    throw new Error("Translator queue status must contain a jobs array.");
  }
  return deepFreeze(structuredClone(value));
}

function requireQueueString(record, field, description) {
  if (typeof record?.[field] !== "string") {
    throw new Error(`Translator queue status ${description} ${field} must be a string.`);
  }
}

function requireSafePositiveQueueInteger(value, field, description) {
  if (!Number.isSafeInteger(value) || value <= 0) {
    throw new Error(
      `Translator queue status ${description} must have a safe positive integer ${field}.`
    );
  }
}

function requireSafeNonnegativeQueueInteger(value, description) {
  if (!Number.isSafeInteger(value) || value < 0) {
    throw new Error(
      `Translator queue status ${description} must be a safe nonnegative integer.`
    );
  }
}

function validateQueueTask(task, jobId, taskIndex) {
  const description = `task ${taskIndex}`;
  if (task === null || typeof task !== "object" || Array.isArray(task)) {
    throw new Error(`Translator queue status ${description} must be an object.`);
  }
  requireSafePositiveQueueInteger(task.id, "task ID", description);
  requireSafePositiveQueueInteger(task.jobId, "jobId", description);
  if (task.jobId !== jobId) {
    throw new Error(`Translator queue status ${description} jobId must match its job ID.`);
  }
  requireQueueString(task, "stage", description);
  if (task.stage !== "whole") {
    throw new Error(`Translator queue status ${description} task stage must be whole.`);
  }
  requireQueueString(task, "status", description);
  if (!QUEUE_TASK_STATUSES.has(task.status)) {
    throw new Error(`Translator queue status ${description} has an invalid task status.`);
  }
  requireQueueString(task, "workerId", description);
  requireSafeNonnegativeQueueInteger(task.attempt, `${description} attempt`);
  requireSafeNonnegativeQueueInteger(
    task.availableAtMs,
    `${description} availableAtMs`
  );
  requireSafeNonnegativeQueueInteger(
    task.leasedUntilMs,
    `${description} leasedUntilMs`
  );
  requireSafeNonnegativeQueueInteger(
    task.leaseGeneration,
    `${description} leaseGeneration`
  );
  requireQueueString(task, "error", description);
}

function validateQueueJob(job, jobIndex) {
  const description = `job ${jobIndex}`;
  if (job === null || typeof job !== "object" || Array.isArray(job)) {
    throw new Error(`Translator queue status ${description} must be an object.`);
  }
  requireSafePositiveQueueInteger(job.id, "job ID", "jobs");
  requireQueueString(job, "inputPath", description);
  requireQueueString(job, "canonicalInputPath", description);
  requireQueueString(job, "containmentPolicy", description);
  if (!QUEUE_CONTAINMENT_POLICIES.has(job.containmentPolicy)) {
    throw new Error(
      `Translator queue status ${description} containmentPolicy is unsupported.`
    );
  }
  requireQueueString(job, "translatorEndpointPolicy", description);
  if (!QUEUE_TRANSLATOR_ENDPOINT_POLICIES.has(job.translatorEndpointPolicy)) {
    throw new Error(
      `Translator queue status ${description} translatorEndpointPolicy is unsupported.`
    );
  }
  requireQueueString(job, "workspaceRoot", description);
  requireQueueString(job, "mode", description);
  if (job.mode !== "whole") {
    throw new Error(`Translator queue status ${description} mode must be whole.`);
  }
  requireQueueString(job, "status", description);
  if (!QUEUE_JOB_STATUSES.has(job.status)) {
    throw new Error(`Translator queue status ${description} has an invalid job status.`);
  }
  requireQueueString(job, "disposition", description);
  if (!Array.isArray(job.tasks) || job.tasks.length === 0) {
    throw new Error(
      `Translator queue status ${description} must contain a nonempty tasks array.`
    );
  }
  job.tasks.forEach((task, taskIndex) => validateQueueTask(task, job.id, taskIndex));
}

function immutableQueueStatusPage(value) {
  if (value === null || typeof value !== "object" || !Array.isArray(value.jobs)) {
    throw new Error("Translator queue status must contain a jobs array.");
  }
  if (!Object.prototype.hasOwnProperty.call(value, "nextCursor")) {
    throw new Error("Translator queue status must include its own nextCursor field.");
  }
  if (value.nextCursor !== null && typeof value.nextCursor !== "string") {
    throw new Error("Translator queue status returned an invalid continuation cursor.");
  }
  value.jobs.forEach(validateQueueJob);
  return deepFreeze(structuredClone(value));
}

function compareCanonicalDecimals(left, right) {
  if (left.length !== right.length) return left.length < right.length ? -1 : 1;
  if (left === right) return 0;
  return left < right ? -1 : 1;
}

function parseQueueStatusCursor(value) {
  if (typeof value !== "string") {
    throw new Error("Translator queue status returned an invalid continuation cursor.");
  }
  const match = value.match(/^v1:(0|[1-9][0-9]*):(0|[1-9][0-9]*)$/);
  if (match === null || compareCanonicalDecimals(match[1], "9223372036854775807") > 0) {
    throw new Error("Translator queue status returned an invalid continuation cursor.");
  }
  if (compareCanonicalDecimals(match[2], match[1]) > 0) {
    throw new Error("Translator queue status returned an invalid continuation cursor.");
  }
  return { snapshotMaxJobId: match[1], afterJobId: match[2] };
}

function requireRunnerString(event, field, maxLength = 2_048) {
  const value = event?.[field];
  if (typeof value !== "string" || value.length === 0 || value.length > maxLength) {
    throw new Error(`runner event ${field} must be a bounded nonempty string`);
  }
  return value;
}

function requireExactRunnerFields(event, expected) {
  const actual = Object.keys(event).sort();
  const wanted = [...expected].sort();
  if (actual.length !== wanted.length || actual.some((field, index) => field !== wanted[index])) {
    throw new Error(`runner ${event.type ?? "unknown"} event has unexpected fields`);
  }
}

function validateRemoteRouteBaseUrl(value) {
  let parsed;
  try {
    parsed = new URL(value);
  } catch {
    throw new Error("runner endpoint event baseUrl must be an absolute URL");
  }
  if (
    !["http:", "https:"].includes(parsed.protocol)
    || parsed.username !== ""
    || parsed.password !== ""
    || parsed.search !== ""
    || parsed.hash !== ""
  ) {
    throw new Error("runner endpoint event baseUrl must identify an HTTP(S) endpoint without credentials");
  }
}

function validateManagedRuntimeBaseUrl(value) {
  let parsed;
  try {
    parsed = new URL(value);
  } catch {
    throw new Error("runner endpoint event baseUrl must be an absolute URL");
  }
  if (
    parsed.protocol !== "http:"
    || !["127.0.0.1", "localhost", "[::1]"].includes(parsed.hostname)
    || parsed.username !== ""
    || parsed.password !== ""
    || parsed.port === ""
    || parsed.pathname !== "/v1"
    || parsed.search !== ""
    || parsed.hash !== ""
  ) {
    throw new Error("runner endpoint event baseUrl must identify a loopback /v1 endpoint");
  }
}

function validateRunnerEvent(event) {
  if (event === null || typeof event !== "object" || Array.isArray(event)) {
    throw new Error("runner event must be an object");
  }
  const type = requireRunnerString(event, "type", 64);
  if (type === "endpoint") {
    requireExactRunnerFields(event, ["type", "action", "model", "baseUrl"]);
    if (!RUNNER_ENDPOINT_ACTIONS.has(event.action)) {
      throw new Error("runner endpoint event action is unsupported");
    }
    requireRunnerString(event, "model", 256);
    const baseUrl = requireRunnerString(event, "baseUrl", 2_048);
    if (event.action === "remote") {
      validateRemoteRouteBaseUrl(baseUrl);
    } else {
      validateManagedRuntimeBaseUrl(baseUrl);
    }
    return event;
  }
  if (type === "route-rejected") {
    requireExactRunnerFields(event, ["type", "route", "category"]);
    const route = requireRunnerString(event, "route", 64);
    if (!/^[A-Za-z0-9._-]+$/.test(route)) {
      throw new Error("runner route event name is invalid");
    }
    if (!RUNNER_ROUTE_CATEGORIES.has(event.category)) {
      throw new Error("runner route event category is unsupported");
    }
    return event;
  }
  if (type === "candidate-rejected") {
    requireExactRunnerFields(event, ["type", "port", "category"]);
    if (!Number.isSafeInteger(event.port) || event.port < 1 || event.port > 65_535) {
      throw new Error("runner candidate event port is invalid");
    }
    if (!RUNNER_CANDIDATE_CATEGORIES.has(event.category)) {
      throw new Error("runner candidate event category is unsupported");
    }
    return event;
  }
  if (type === "error") {
    requireExactRunnerFields(event, ["type", "category", "message"]);
    const category = requireRunnerString(event, "category", 128);
    if (!/^[a-z0-9_]+$/.test(category)) {
      throw new Error("runner error event category is invalid");
    }
    requireRunnerString(event, "message", 2_048);
    return event;
  }
  throw new Error(`runner event type is unsupported: ${type}`);
}

function createRunnerObserver({
  child,
  stdoutMaxBytes,
  stderrMaxBytes,
  maxEvents,
  onEndpoint,
  onProtocolError
}) {
  const decoder = new StringDecoder("utf8");
  let stdoutBytes = 0;
  let stderrBytes = 0;
  let stdoutBuffer = "";
  let stderrTail = Buffer.alloc(0);
  let eventCount = 0;
  let endpointSeen = false;
  let structuredError = null;
  let protocolError = null;
  let finished = false;

  function fail(message) {
    if (protocolError !== null) return;
    protocolError = new Error(message);
    onProtocolError(protocolError);
  }

  function consumeLine(line) {
    if (protocolError !== null || line.length === 0) return;
    eventCount += 1;
    if (eventCount > maxEvents) {
      fail(`Translation runner event count exceeded its ${maxEvents}-event limit.`);
      return;
    }
    let parsed;
    try {
      parsed = JSON.parse(line);
    } catch {
      fail("Translation runner emitted a malformed JSON event.");
      return;
    }
    let event;
    try {
      event = validateRunnerEvent(parsed);
    } catch (error) {
      fail(`Translation runner emitted an invalid event: ${errorMessage(error)}.`);
      return;
    }
    if (event.type === "endpoint") {
      if (endpointSeen) {
        fail("Translation runner emitted more than one endpoint event.");
        return;
      }
      endpointSeen = true;
      onEndpoint({ action: event.action, model: event.model, baseUrl: event.baseUrl });
    } else if (event.type === "error") {
      if (structuredError !== null) {
        fail("Translation runner emitted more than one error event.");
        return;
      }
      structuredError = event.message;
    }
  }

  function consumeStdoutText(text) {
    stdoutBuffer += text;
    let boundary;
    while ((boundary = stdoutBuffer.indexOf("\n")) !== -1) {
      const line = stdoutBuffer.slice(0, boundary).replace(/\r$/, "");
      stdoutBuffer = stdoutBuffer.slice(boundary + 1);
      consumeLine(line);
    }
  }

  function onStdout(chunk) {
    const buffer = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    stdoutBytes += buffer.length;
    if (stdoutBytes > stdoutMaxBytes) {
      fail(`Translation runner stdout exceeded its ${stdoutMaxBytes}-byte limit.`);
      return;
    }
    consumeStdoutText(decoder.write(buffer));
  }

  function onStderr(chunk) {
    const buffer = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    stderrBytes += buffer.length;
    if (stderrBytes > stderrMaxBytes) {
      fail(`Translation runner stderr exceeded its ${stderrMaxBytes}-byte limit.`);
    }
    const bounded = buffer.length > stderrMaxBytes
      ? buffer.subarray(buffer.length - stderrMaxBytes)
      : buffer;
    stderrTail = Buffer.concat([stderrTail, bounded]);
    if (stderrTail.length > stderrMaxBytes) {
      stderrTail = stderrTail.subarray(stderrTail.length - stderrMaxBytes);
    }
  }

  if (child.stdout?.on && child.stderr?.on) {
    child.stdout.on("data", onStdout);
    child.stderr.on("data", onStderr);
  } else {
    fail("Translation runner did not expose piped stdout and stderr.");
  }

  return {
    finish() {
      if (!finished) {
        finished = true;
        if (child.stdout?.off) child.stdout.off("data", onStdout);
        if (child.stderr?.off) child.stderr.off("data", onStderr);
        if (protocolError === null) {
          consumeStdoutText(decoder.end());
          if (stdoutBuffer.length > 0) {
            consumeLine(stdoutBuffer.replace(/\r$/, ""));
            stdoutBuffer = "";
          }
        }
      }
      const stderrLines = stderrTail.toString("utf8")
        .replace(/\x1b\[[0-?]*[ -/]*[@-~]/g, "")
        .split(/\r?\n/)
        .map((line) => line.trim())
        .filter(Boolean);
      return {
        protocolError,
        structuredError,
        stderrDiagnostic: stderrLines.at(-1) ?? null
      };
    }
  };
}

function jobPathState(job) {
  const taskStatuses = Array.isArray(job.tasks)
    ? job.tasks.map((task) => task?.status)
    : [];

  if (job.status === "running" || taskStatuses.includes("running")) {
    return "translating";
  }
  if (job.status === "queued" || taskStatuses.includes("queued")) {
    return "queued";
  }
  if (job.status === "failed" || taskStatuses.includes("failed")) {
    return "failed";
  }
  return null;
}

function pathStatesFor(snapshot) {
  const newestByPath = new Map();

  snapshot.jobs.forEach((job, index) => {
    if (job?.mode !== "whole" || typeof job.inputPath !== "string") {
      return;
    }
    const current = newestByPath.get(job.inputPath);
    const id = Number.isFinite(job.id) ? job.id : index;
    if (!current || id >= current.id) {
      newestByPath.set(job.inputPath, { id, job });
    }
  });

  const states = {};
  for (const [inputPath, { job }] of newestByPath) {
    const state = jobPathState(job);
    if (state !== null) {
      states[inputPath] = state;
    }
  }
  return deepFreeze(states);
}

function commandStdout(result) {
  if (typeof result === "string") {
    return result;
  }
  return result?.stdout ?? "";
}

function errorMessage(error) {
  return error instanceof Error ? error.message : String(error);
}

function containmentErrorCategory(error) {
  if (CONTAINMENT_CATEGORIES.has(error?.category)) return error.category;
  for (const value of [error?.stderr, error?.stdout, errorMessage(error)]) {
    if (typeof value !== "string") continue;
    const match = value.match(
      /^(?:error:\s+)?containment:(input_outside_library|input_changed|library_root_changed|job_contract_conflict):/m
    );
    if (match) return match[1];
  }
  return null;
}

function commandLabel(command, args) {
  return [path.basename(command), ...args].join(" ");
}

function copyCommandErrorDetails(target, source) {
  for (const property of ["code", "signal", "killed", "stdout", "stderr"]) {
    if (source?.[property] !== undefined) target[property] = source[property];
  }
  return target;
}

function normalizeCommandError(error, { command, args, timeoutMs, maxBuffer }) {
  const label = commandLabel(command, args);
  if (error?.commandDeadline === true || (
    error?.killed === true && error?.signal === "SIGKILL"
  )) {
    return copyCommandErrorDetails(
      new Error(`Translator command ${label} timed out after ${timeoutMs} ms.`, { cause: error }),
      error
    );
  }
  if (
    error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER"
    || /maxbuffer|stdout maxbuffer|stderr maxbuffer/i.test(errorMessage(error))
  ) {
    return copyCommandErrorDetails(
      new Error(
        `Translator command ${label} exceeded its ${maxBuffer}-byte output limit.`,
        { cause: error }
      ),
      error
    );
  }
  return error instanceof Error ? error : new Error(String(error));
}

function commandResultError(command, args, result) {
  const detail = result.code === null
    ? ` after signal ${result.signal ?? "unknown"}`
    : ` with status ${result.code}`;
  return copyCommandErrorDetails(
    new Error(`Translator command ${commandLabel(command, args)} exited${detail}.`),
    result
  );
}

function closeChildObserver(child) {
  let settled = false;
  let resolveTerminal;
  const promise = new Promise((resolve) => {
    resolveTerminal = resolve;
  });
  const listeners = {
    close: (code, signal) => settle({ event: "close", code, signal }),
    error: (error) => settle({ event: "error", error })
  };

  function cancel() {
    child.removeListener("close", listeners.close);
    child.removeListener("error", listeners.error);
  }

  function settle(result) {
    if (settled) return;
    settled = true;
    cancel();
    resolveTerminal(result);
  }

  child.once("close", listeners.close);
  child.once("error", listeners.error);
  return { promise, cancel };
}

function terminalChildObserver(child) {
  let settled = false;
  let resolveTerminal;
  const promise = new Promise((resolve) => {
    resolveTerminal = resolve;
  });
  const listeners = {
    exit: (code, signal) => settle({ event: "exit", code, signal }),
    close: (code, signal) => settle({ event: "close", code, signal }),
    error: (error) => settle({ event: "error", error })
  };

  function cancel() {
    child.removeListener("exit", listeners.exit);
    child.removeListener("close", listeners.close);
    child.removeListener("error", listeners.error);
  }

  function settle(result) {
    if (settled) return;
    settled = true;
    cancel();
    resolveTerminal(result);
  }

  child.once("exit", listeners.exit);
  child.once("close", listeners.close);
  child.once("error", listeners.error);
  if (
    (child.exitCode !== undefined && child.exitCode !== null)
    || (child.signalCode !== undefined && child.signalCode !== null)
  ) {
    settle({ event: "already-exited", code: child.exitCode, signal: child.signalCode });
  }
  return { promise, cancel };
}

function settleByDeadline(promise, timeoutMs) {
  let timer;
  const deadline = new Promise((resolve) => {
    timer = setTimeout(() => resolve(null), timeoutMs);
  });
  return Promise.race([promise, deadline]).finally(() => clearTimeout(timer));
}

async function conditionByDeadline(condition, timeoutMs) {
  const deadline = Date.now() + timeoutMs;
  while (true) {
    if (condition()) return true;
    const remaining = deadline - Date.now();
    if (remaining <= 0) return condition();
    await new Promise((resolve) => setTimeout(resolve, Math.min(20, remaining)));
  }
}

async function runOwnedCommand({
  command,
  args,
  env,
  spawnFn,
  processKillFn,
  timeoutMs,
  termGraceMs,
  killWaitMs,
  maxBuffer
}) {
  let child;
  try {
    child = spawnFn(command, args, {
      env,
      detached: true,
      stdio: ["ignore", "pipe", "pipe"]
    });
  } catch (error) {
    throw error instanceof Error ? error : new Error(String(error));
  }

  const terminal = closeChildObserver(child);
  const processGroupId = Number.isInteger(child.pid) && child.pid > 1
    ? child.pid
    : null;
  const stdoutChunks = [];
  const stderrChunks = [];
  let stdoutBytes = 0;
  let stderrBytes = 0;
  let forceFailure = null;
  let resolveForced;
  const forced = new Promise((resolve) => {
    resolveForced = resolve;
  });

  function output() {
    return {
      stdout: Buffer.concat(stdoutChunks).toString("utf8"),
      stderr: Buffer.concat(stderrChunks).toString("utf8")
    };
  }

  function force(error) {
    if (forceFailure !== null) return;
    forceFailure = error;
    resolveForced({ event: "forced", error });
  }

  function capture(stream, chunks, channel) {
    if (stream === null || stream === undefined) {
      force(new Error(`Translator command ${commandLabel(command, args)} did not expose ${channel}.`));
      return;
    }
    stream.on("data", (chunk) => {
      const buffer = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
      if (channel === "stdout") {
        stdoutBytes += buffer.length;
        if (stdoutBytes > maxBuffer) {
          const error = new Error("stdout maxBuffer exceeded");
          error.code = "ERR_CHILD_PROCESS_STDIO_MAXBUFFER";
          force(error);
          return;
        }
      } else {
        stderrBytes += buffer.length;
        if (stderrBytes > maxBuffer) {
          const error = new Error("stderr maxBuffer exceeded");
          error.code = "ERR_CHILD_PROCESS_STDIO_MAXBUFFER";
          force(error);
          return;
        }
      }
      chunks.push(buffer);
    });
    stream.on("error", force);
  }

  function groupIsAlive() {
    if (processGroupId === null) {
      return child.exitCode === null && child.signalCode === null;
    }
    try {
      processKillFn(-processGroupId, 0);
      return true;
    } catch (error) {
      if (error?.code === "ESRCH") return false;
      if (error?.code === "EPERM") return true;
      throw error;
    }
  }

  function signalOwnedCommand(signal) {
    if (processGroupId === null) {
      return child.kill(signal);
    }
    try {
      processKillFn(-processGroupId, signal);
      return true;
    } catch (error) {
      if (error?.code === "ESRCH") return false;
      throw error;
    }
  }

  async function stopOwnedCommand() {
    signalOwnedCommand("SIGTERM");
    let [groupStopped, terminalResult] = await Promise.all([
      conditionByDeadline(() => !groupIsAlive(), termGraceMs),
      settleByDeadline(terminal.promise, termGraceMs)
    ]);
    if (groupStopped && terminalResult !== null) return;

    signalOwnedCommand("SIGKILL");
    [groupStopped, terminalResult] = await Promise.all([
      conditionByDeadline(() => !groupIsAlive(), killWaitMs),
      settleByDeadline(terminal.promise, killWaitMs)
    ]);
    if (!groupStopped || terminalResult === null) {
      throw new Error(
        `Translator command ${commandLabel(command, args)} did not stop within ${termGraceMs + killWaitMs} ms.`
      );
    }
  }

  capture(child.stdout, stdoutChunks, "stdout");
  capture(child.stderr, stderrChunks, "stderr");
  let timeoutTimer;
  const timeout = new Promise((resolve) => {
    timeoutTimer = setTimeout(() => {
      const error = new Error("command deadline expired");
      error.code = "ETIMEDOUT";
      error.commandDeadline = true;
      resolve({ event: "forced", error });
    }, timeoutMs);
  });

  try {
    let result = await Promise.race([terminal.promise, forced, timeout]);
    if (result.event === "close" && forceFailure === null && !groupIsAlive()) {
      const details = { ...output(), code: result.code, signal: result.signal };
      if (result.code === 0) return details;
      throw commandResultError(command, args, details);
    }

    if (result.event === "error" && forceFailure === null && !groupIsAlive()) {
      throw copyCommandErrorDetails(result.error, output());
    }

    if (result.event === "close" && forceFailure === null) {
      const error = new Error(
        `Translator command ${commandLabel(command, args)} left its owned process group running.`
      );
      error.code = "EOWNEDPROCESSGROUP";
      forceFailure = error;
    } else if (result.event === "forced") {
      forceFailure = result.error;
    } else if (result.event === "error" && forceFailure === null) {
      forceFailure = result.error;
    }

    await stopOwnedCommand();
    throw copyCommandErrorDetails(forceFailure, output());
  } finally {
    clearTimeout(timeoutTimer);
    terminal.cancel();
  }
}

function preflightFailure(document, cause) {
  if (document === null || typeof document !== "object" || document.ok !== false) {
    return null;
  }
  const errors = Array.isArray(document.errors) ? document.errors : [];
  const details = errors.map((error) => {
    const name = typeof error?.name === "string" ? error.name : "dependency";
    const message = typeof error?.message === "string" ? error.message : "validation failed";
    const location = typeof error?.path === "string" && error.path !== ""
      ? ` (${error.path})`
      : "";
    return `${name}: ${message}${location}`;
  });
  const failure = new Error(
    details.length > 0
      ? `Translator preflight failed: ${details.join("; ")}`
      : "Translator preflight did not report success.",
    cause === undefined ? undefined : { cause }
  );
  failure.preflightErrors = deepFreeze(structuredClone(errors));
  return failure;
}

export function createTranslationManager(options) {
  const {
    translatorCommand,
    translatorRunner,
    translationWorkspaceRoot,
    eventBroker,
    execFileFn,
    commandSpawnFn = spawn,
    spawnFn = spawn,
    setIntervalFn = setInterval,
    clearIntervalFn = clearInterval,
    pollIntervalMs = 1000,
    commandTimeoutMs = DEFAULT_TRANSLATOR_COMMAND_TIMEOUT_MS,
    commandTermGraceMs = DEFAULT_TRANSLATOR_COMMAND_TERM_GRACE_MS,
    commandKillWaitMs = DEFAULT_TRANSLATOR_COMMAND_KILL_WAIT_MS,
    commandMaxBuffer = DEFAULT_TRANSLATOR_COMMAND_MAX_BUFFER,
    statusPageSize = DEFAULT_QUEUE_STATUS_PAGE_SIZE,
    statusMaxJobs = DEFAULT_QUEUE_STATUS_MAX_JOBS,
    runnerTermGraceMs = DEFAULT_TRANSLATION_RUNNER_TERM_GRACE_MS,
    runnerKillWaitMs = DEFAULT_TRANSLATION_RUNNER_KILL_WAIT_MS,
    runnerStdoutMaxBytes = DEFAULT_TRANSLATION_RUNNER_STDOUT_MAX_BYTES,
    runnerStderrMaxBytes = DEFAULT_TRANSLATION_RUNNER_STDERR_MAX_BYTES,
    runnerMaxEvents = DEFAULT_TRANSLATION_RUNNER_MAX_EVENTS,
    processKillFn = (pid, signal) => process.kill(pid, signal),
    initialSnapshot = { jobs: [] }
  } = options;

  if (!Number.isInteger(statusPageSize) || statusPageSize < 1 || statusPageSize > 100) {
    throw new Error("Translation queue status page size must be an integer from 1 to 100.");
  }
  if (
    !Number.isSafeInteger(statusMaxJobs)
    || statusMaxJobs < 1
    || statusMaxJobs > DEFAULT_QUEUE_STATUS_MAX_JOBS
  ) {
    throw new Error(
      `Translation queue status aggregate limit must be an integer from 1 to ${DEFAULT_QUEUE_STATUS_MAX_JOBS}.`
    );
  }
  for (const [value, maximum, label] of [
    [runnerStdoutMaxBytes, DEFAULT_TRANSLATION_RUNNER_STDOUT_MAX_BYTES, "stdout byte limit"],
    [runnerStderrMaxBytes, DEFAULT_TRANSLATION_RUNNER_STDERR_MAX_BYTES, "stderr byte limit"],
    [runnerMaxEvents, DEFAULT_TRANSLATION_RUNNER_MAX_EVENTS, "event limit"]
  ]) {
    if (!Number.isSafeInteger(value) || value < 1 || value > maximum) {
      throw new Error(`Translation runner ${label} must be an integer from 1 to ${maximum}.`);
    }
  }

  const translatorEnv = {
    ...process.env,
    VIDEO_TRANSLATOR_BIN: translatorCommand,
    VIDEO_TRANSLATOR_WORKSPACE_ROOT: translationWorkspaceRoot,
    VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS: String(runnerTermGraceMs / 1000)
  };
  const workerId = `web-${process.pid}-${randomUUID()}`;

  let cachedSnapshot = immutableSnapshot(initialSnapshot);
  let cachedPathStates = pathStatesFor(cachedSnapshot);
  let runnerChild = null;
  let runnerFinishing = false;
  const runnerObservers = new WeakMap();
  let reconciliationError = null;
  let pollTimer = null;
  let pollInFlight = false;
  let refreshTail = Promise.resolve();
  let submissionTail = Promise.resolve();
  let closing = false;
  let closePromise = null;
  const activeCommands = new Set();

  function publish(type, payload = {}) {
    eventBroker?.publish(type, payload);
  }

  function hasActionableJobs() {
    return Object.values(cachedPathStates).some((state) => ACTIVE_STATES.has(state));
  }

  function stopPolling() {
    if (pollTimer !== null) {
      clearIntervalFn(pollTimer);
      pollTimer = null;
    }
  }

  async function poll() {
    if (pollInFlight || closing) {
      return;
    }
    pollInFlight = true;
    const observedRunnerChild = runnerChild;
    try {
      await refresh();
      if (observedRunnerChild === null || observedRunnerChild === runnerChild) {
        await reconcile();
      }
    } catch (error) {
      if (reconciliationError === null) {
        reconciliationError = error;
        publish("translation:error", { message: errorMessage(error) });
      }
    } finally {
      pollInFlight = false;
      updatePolling();
    }
  }

  function updatePolling() {
    const needed = !closing && (runnerChild !== null || hasActionableJobs());
    if (needed && pollTimer === null) {
      pollTimer = setIntervalFn(() => {
        void poll();
      }, pollIntervalMs);
      pollTimer?.unref?.();
    } else if (!needed) {
      stopPolling();
    }
  }

  function publishPathStateChanges(previousStates, nextStates) {
    const inputPaths = new Set([
      ...Object.keys(previousStates),
      ...Object.keys(nextStates)
    ]);
    for (const inputPath of inputPaths) {
      const previous = previousStates[inputPath] ?? null;
      const next = nextStates[inputPath] ?? null;
      if (previous !== next) {
        publish("translation:update", { inputPath, status: next });
      }
    }
  }

  async function runFileNow(command, args) {
    const commandOptions = {
      env: translatorEnv,
      encoding: "utf8",
      timeout: commandTimeoutMs,
      maxBuffer: commandMaxBuffer,
      killSignal: "SIGKILL"
    };
    try {
      if (typeof execFileFn !== "function") {
        return await runOwnedCommand({
          command,
          args,
          env: translatorEnv,
          spawnFn: commandSpawnFn,
          processKillFn,
          timeoutMs: commandTimeoutMs,
          termGraceMs: commandTermGraceMs,
          killWaitMs: commandKillWaitMs,
          maxBuffer: commandMaxBuffer
        });
      }

      let operation;
      try {
        operation = Promise.resolve(execFileFn(command, args, commandOptions));
      } catch (error) {
        throw error;
      }
      let deadlineTimer;
      const hardDeadline = new Promise((_, reject) => {
        deadlineTimer = setTimeout(() => {
          const error = new Error("command deadline expired");
          error.code = "ETIMEDOUT";
          error.commandDeadline = true;
          reject(error);
        }, commandTimeoutMs + commandKillWaitMs);
      });
      try {
        return await Promise.race([operation, hardDeadline]);
      } finally {
        clearTimeout(deadlineTimer);
      }
    } catch (error) {
      throw normalizeCommandError(error, {
        command,
        args,
        timeoutMs: commandTimeoutMs,
        maxBuffer: commandMaxBuffer
      });
    }
  }

  function runFile(command, args) {
    if (closing) {
      return Promise.reject(new Error("Translation manager is closing."));
    }
    const operation = runFileNow(command, args);
    activeCommands.add(operation);
    operation.then(
      () => activeCommands.delete(operation),
      () => activeCommands.delete(operation)
    );
    return operation;
  }

  async function preflight() {
    let result;
    try {
      result = await runFile(translatorRunner, ["preflight", "--json", "--plain"]);
    } catch (error) {
      const stdout = commandStdout(error);
      if (stdout !== "") {
        let document;
        try {
          document = JSON.parse(stdout);
        } catch {
          document = null;
        }
        const failure = preflightFailure(document, error);
        if (failure !== null) {
          throw failure;
        }
      }
      throw error;
    }
    let document;
    try {
      document = JSON.parse(commandStdout(result));
    } catch (error) {
      throw new Error(`Translator preflight returned invalid JSON: ${errorMessage(error)}`);
    }
    if (document === null || typeof document !== "object" || document.ok !== true) {
      throw preflightFailure(document) ?? new Error("Translator preflight did not report success.");
    }
    return deepFreeze(structuredClone(document));
  }

  async function refreshNow() {
    const jobs = [];
    const seenCursors = new Set();
    let cursor = null;
    let snapshotMaxJobId = null;
    let previousAfterJobId = null;
    let previousJobId = null;
    while (true) {
      const args = ["queue-status", "--json", "--page-size", String(statusPageSize)];
      if (cursor !== null) args.push("--cursor", cursor);
      const result = await runFile(translatorCommand, args);
      let parsed;
      try {
        parsed = JSON.parse(commandStdout(result));
      } catch (error) {
        throw new Error(`Translator queue status returned invalid JSON: ${errorMessage(error)}`);
      }

      const page = immutableQueueStatusPage(parsed);
      if (page.jobs.length > statusPageSize) {
        throw new Error(
          `Translator queue status returned more than ${statusPageSize} jobs in one page.`
        );
      }
      if (jobs.length + page.jobs.length > statusMaxJobs) {
        throw new Error(
          `Translator queue status exceeded its ${statusMaxJobs}-job aggregate limit.`
        );
      }

      let nextPosition = null;
      if (parsed.nextCursor !== null) {
        nextPosition = parseQueueStatusCursor(parsed.nextCursor);
        if (seenCursors.has(parsed.nextCursor)) {
          throw new Error("Translator queue status returned a repeated continuation cursor.");
        }
        if (
          snapshotMaxJobId !== null
          && nextPosition.snapshotMaxJobId !== snapshotMaxJobId
        ) {
          throw new Error("Translator queue status changed its cursor high-watermark.");
        }
        if (
          previousAfterJobId !== null
          && compareCanonicalDecimals(nextPosition.afterJobId, previousAfterJobId) <= 0
        ) {
          throw new Error("Translator queue status cursor did not advance.");
        }
        if (page.jobs.length === 0) {
          throw new Error("Translator queue status returned an empty page with a continuation cursor.");
        }
        snapshotMaxJobId ??= nextPosition.snapshotMaxJobId;
      }

      for (const job of page.jobs) {
        if (previousJobId !== null && job.id <= previousJobId) {
          throw new Error("Translator queue status must return strictly ascending job IDs across pages.");
        }
        if (
          snapshotMaxJobId !== null
          && compareCanonicalDecimals(String(job.id), snapshotMaxJobId) > 0
        ) {
          throw new Error("Translator queue status job ID exceeds its cursor high-watermark.");
        }
        previousJobId = job.id;
      }

      if (
        nextPosition !== null
        && nextPosition.afterJobId !== String(page.jobs.at(-1).id)
      ) {
        throw new Error("Translator queue status cursor after position must equal the last page job ID.");
      }

      jobs.push(...page.jobs);
      if (nextPosition === null) break;
      if (jobs.length >= statusMaxJobs) {
        throw new Error(
          `Translator queue status exceeded its ${statusMaxJobs}-job aggregate limit.`
        );
      }
      seenCursors.add(parsed.nextCursor);
      previousAfterJobId = nextPosition.afterJobId;
      cursor = parsed.nextCursor;
    }

    const nextSnapshot = immutableSnapshot({ jobs });
    const nextPathStates = pathStatesFor(nextSnapshot);
    const previousPathStates = cachedPathStates;
    cachedSnapshot = nextSnapshot;
    cachedPathStates = nextPathStates;
    publishPathStateChanges(previousPathStates, nextPathStates);
    updatePolling();
    return cachedSnapshot;
  }

  function refresh() {
    const operation = refreshTail.then(refreshNow, refreshNow);
    refreshTail = operation.catch(() => {});
    return operation;
  }

  function latchRunnerError(message) {
    if (reconciliationError !== null || closing) {
      return;
    }
    reconciliationError = new Error(message);
    publish("translation:error", { message });
  }

  function stopRunnerForProtocolError(child, error) {
    latchRunnerError(errorMessage(error));
    if (closing || runnerChild !== child) return;
    try {
      if (Number.isInteger(child.pid) && child.pid > 1) {
        processKillFn(-child.pid, "SIGTERM");
      } else {
        child.kill("SIGTERM");
      }
    } catch (signalError) {
      if (signalError?.code !== "ESRCH") {
        child.kill?.("SIGTERM");
      }
    }
  }

  async function finishRunner(child, code, signal, spawnError) {
    if (runnerChild !== child) {
      return;
    }
    runnerChild = null;

    if (closing) {
      runnerObservers.get(child)?.finish();
      runnerObservers.delete(child);
      updatePolling();
      return;
    }
    if (spawnError) {
      runnerObservers.get(child)?.finish();
      runnerObservers.delete(child);
      latchRunnerError(`Translation runner failed to start: ${errorMessage(spawnError)}`);
      updatePolling();
      return;
    }
    const observation = runnerObservers.get(child)?.finish() ?? {
      protocolError: new Error("Translation runner output observer is unavailable."),
      structuredError: null,
      stderrDiagnostic: null
    };
    runnerObservers.delete(child);
    if (observation.protocolError !== null) {
      latchRunnerError(errorMessage(observation.protocolError));
      updatePolling();
      return;
    }
    if (observation.structuredError !== null) {
      latchRunnerError(observation.structuredError);
      updatePolling();
      return;
    }
    if (code !== 0) {
      if (observation.stderrDiagnostic !== null) {
        latchRunnerError(observation.stderrDiagnostic);
        updatePolling();
        return;
      }
      const detail = code === null
        ? ` after signal ${signal ?? "unknown"}`
        : ` with status ${code}`;
      latchRunnerError(`Translation runner exited${detail}.`);
      updatePolling();
      return;
    }

    runnerFinishing = true;
    try {
      await refresh();
      if (closing) {
        return;
      }
      if (hasActionableJobs()) {
        runnerFinishing = false;
        await reconcile();
      } else if (runnerChild === null) {
        publish("translation:idle", {});
      }
    } catch (error) {
      latchRunnerError(errorMessage(error));
    } finally {
      runnerFinishing = false;
      updatePolling();
    }
  }

  async function reconcile() {
    if (
      closing
      || runnerChild !== null
      || runnerFinishing
      || reconciliationError !== null
      || !hasActionableJobs()
    ) {
      updatePolling();
      return;
    }

    let child;
    try {
      child = spawnFn(
        translatorRunner,
        ["queue-drain", "--worker-id", workerId, "--plain", "--json-events"],
        {
          env: translatorEnv,
          stdio: ["ignore", "pipe", "pipe"],
          detached: true
        }
      );
    } catch (error) {
      latchRunnerError(`Translation runner failed to start: ${errorMessage(error)}`);
      updatePolling();
      return;
    }

    runnerChild = child;
    runnerObservers.set(child, createRunnerObserver({
      child,
      stdoutMaxBytes: runnerStdoutMaxBytes,
      stderrMaxBytes: runnerStderrMaxBytes,
      maxEvents: runnerMaxEvents,
      onEndpoint: (payload) => publish("translation:runtime", payload),
      onProtocolError: (error) => stopRunnerForProtocolError(child, error)
    }));
    let finished = false;
    child.once("error", (error) => {
      if (finished) {
        return;
      }
      finished = true;
      void finishRunner(child, null, null, error);
    });
    child.once("exit", (code, signal) => {
      if (finished) {
        return;
      }
      finished = true;
      void finishRunner(child, code, signal, null);
    });
    updatePolling();
  }

  async function submitPathsNow(paths, submissionOptions = {}) {
    if (closing) {
      throw new Error("Translation manager is closing.");
    }
    reconciliationError = null;

    const queuedPaths = [];
    const duplicatePaths = [];
    const failures = [];
    const activePaths = new Set(
      Object.entries(cachedPathStates)
        .filter(([, state]) => ACTIVE_STATES.has(state))
        .map(([inputPath]) => inputPath)
    );
    const pendingPaths = [];
    const seenPaths = new Set();
    const containmentRequired = Object.prototype.hasOwnProperty.call(
      submissionOptions,
      "containmentContracts"
    );
    const containmentContracts = Array.isArray(submissionOptions.containmentContracts)
      ? submissionOptions.containmentContracts
      : [];
    const containmentByLogicalPath = new Map(
      containmentContracts.map((contract) => [
        typeof contract?.logicalInputPath === "string"
          ? path.resolve(contract.logicalInputPath)
          : contract?.logicalInputPath,
        contract
      ])
    );

    for (const inputPath of paths) {
      if (
        seenPaths.has(inputPath)
        || ((!containmentRequired || submissionOptions.retranslate === true) && activePaths.has(inputPath))
      ) {
        duplicatePaths.push(inputPath);
      } else {
        seenPaths.add(inputPath);
        pendingPaths.push(inputPath);
      }
    }

    if (pendingPaths.length > 0) {
      await preflight();
      for (let index = 0; index < pendingPaths.length; index += 1) {
        const inputPath = pendingPaths[index];
        if (closing) {
          for (const unsubmittedPath of pendingPaths.slice(index)) {
            failures.push({
              path: unsubmittedPath,
              error: "Translation manager is closing."
            });
          }
          break;
        }
        try {
          const containment = containmentByLogicalPath.get(path.resolve(inputPath));
          if (containmentRequired && containment === undefined) {
            throw new TranslationContainmentError("input_changed");
          }
          const submitArgs = [
            "--queue-submit",
            "--queue-mode",
            "whole",
            "--translator-endpoint-policy",
            "managed"
          ];
          if (submissionOptions.retranslate === true) submitArgs.push("--retranslate");
          if (containment !== undefined) {
            await revalidateLibraryContainment(containment);
            submitArgs.push(
              "--containment-policy",
              containment.policy,
              "--logical-input-path",
              containment.logicalInputPath,
              "--permitted-library-root",
              containment.permittedLibraryRoot,
              "--permitted-library-root-device",
              containment.permittedLibraryRootDevice,
              "--permitted-library-root-inode",
              containment.permittedLibraryRootInode,
              "--input-device",
              containment.inputDevice,
              "--input-inode",
              containment.inputInode,
              containment.canonicalInputPath
            );
          } else {
            submitArgs.push(inputPath);
          }
          await runFile(translatorRunner, submitArgs);
          if (containmentRequired && activePaths.has(inputPath)) {
            duplicatePaths.push(inputPath);
          } else {
            queuedPaths.push(inputPath);
          }
        } catch (error) {
          const category = containmentErrorCategory(error);
          failures.push({
            path: inputPath,
            ...(category ? { category } : {}),
            error: errorMessage(error)
          });
        }
      }
      if (!closing) await refresh();
    }

    await reconcile();
    return { queuedPaths, duplicatePaths, failures };
  }

  function submitPaths(paths, submissionOptions) {
    const operation = submissionTail.then(
      () => submitPathsNow(paths, submissionOptions),
      () => submitPathsNow(paths, submissionOptions)
    );
    submissionTail = operation.catch(() => {});
    return operation;
  }

  async function start() {
    if (closing) {
      throw new Error("Translation manager is closing.");
    }
    reconciliationError = null;
    await refresh();
    await reconcile();
  }

  function decorateVideos(videos) {
    return videos.map((video) => {
      let translationStatus = null;
      if (!video.translationEligible) {
        translationStatus = "unsupported";
      } else if (ACTIVE_STATES.has(cachedPathStates[video.absolutePath])) {
        translationStatus = cachedPathStates[video.absolutePath];
      } else if (video.hasSubtitle) {
        translationStatus = "translated";
      } else {
        translationStatus = cachedPathStates[video.absolutePath] ?? null;
      }
      return {
        ...video,
        translationStatus,
        ...(video.hasSubtitle && cachedPathStates[video.absolutePath] === "failed"
          ? { translationError: "Latest translation failed. Existing subtitles were kept." }
          : {})
      };
    });
  }

  function isBusyPath(inputPath, { recursive = false } = {}) {
    const candidate = path.resolve(inputPath);
    for (const [queuedPath, state] of Object.entries(cachedPathStates)) {
      if (!ACTIVE_STATES.has(state)) {
        continue;
      }
      const activePath = path.resolve(queuedPath);
      if (candidate === activePath) {
        return true;
      }
      if (recursive) {
        const relative = path.relative(candidate, activePath);
        if (relative !== "" && relative !== ".." && !relative.startsWith(`..${path.sep}`) && !path.isAbsolute(relative)) {
          return true;
        }
      }
    }
    return false;
  }

  async function close() {
    if (closePromise !== null) {
      return closePromise;
    }
    closing = true;
    stopPolling();
    const commandSettlementTimeoutMs =
      commandTimeoutMs + commandTermGraceMs + commandKillWaitMs;
    const commandSettlement = (async () => {
      const pending = [...new Set([
        refreshTail,
        submissionTail,
        ...activeCommands
      ])];
      const commandsSettled = await settleByDeadline(
        Promise.allSettled(pending),
        commandSettlementTimeoutMs
      );
      if (commandsSettled === null || activeCommands.size > 0) {
        throw new Error(
          `Translator commands did not settle within ${commandSettlementTimeoutMs} ms.`
        );
      }
    })();

    const runnerClosePromise = (async () => {
      const child = runnerChild;
      if (child === null) {
        return;
      }
      const terminal = terminalChildObserver(child);
      const processGroupId = Number.isInteger(child.pid) && child.pid > 1
        ? child.pid
        : null;

      function groupIsAlive() {
        if (processGroupId === null) return false;
        try {
          processKillFn(-processGroupId, 0);
          return true;
        } catch (error) {
          if (error?.code === "ESRCH") return false;
          if (error?.code === "EPERM") return true;
          throw error;
        }
      }

      function signalOwnedRunner(signal) {
        if (processGroupId === null) {
          child.kill(signal);
          return true;
        }
        try {
          processKillFn(-processGroupId, signal);
          return true;
        } catch (error) {
          if (error?.code === "ESRCH") return false;
          throw error;
        }
      }

      try {
        signalOwnedRunner("SIGTERM");
        if (processGroupId === null) {
          let terminalResult = await settleByDeadline(terminal.promise, runnerTermGraceMs);
          if (terminalResult === null) {
            signalOwnedRunner("SIGKILL");
            terminalResult = await settleByDeadline(terminal.promise, runnerKillWaitMs);
          }
          if (terminalResult === null) {
            throw new Error(
              `Translation runner did not stop within ${runnerTermGraceMs + runnerKillWaitMs} ms.`
            );
          }
          throwIfRunnerCleanupFailed(terminalResult);
          return;
        }

        let groupStopped = await conditionByDeadline(() => !groupIsAlive(), runnerTermGraceMs);
        if (!groupStopped) {
          signalOwnedRunner("SIGKILL");
          const [killStopped, terminalResult] = await Promise.all([
            conditionByDeadline(() => !groupIsAlive(), runnerKillWaitMs),
            settleByDeadline(terminal.promise, runnerKillWaitMs)
          ]);
          groupStopped = killStopped;
          if (!groupStopped || terminalResult === null) {
            throw new Error(
              `Translation runner did not stop within ${runnerTermGraceMs + runnerKillWaitMs} ms.`
            );
          }
          throwIfRunnerCleanupFailed(terminalResult);
          return;
        }

        const terminalResult = await settleByDeadline(terminal.promise, runnerKillWaitMs);
        if (terminalResult === null) {
          throw new Error(
            `Translation runner did not stop within ${runnerTermGraceMs + runnerKillWaitMs} ms.`
          );
        }
        throwIfRunnerCleanupFailed(terminalResult);
      } finally {
        terminal.cancel();
        if (runnerChild === child) {
          runnerChild = null;
        }
      }
    })();
    closePromise = Promise.allSettled([runnerClosePromise, commandSettlement]).then((results) => {
      const errors = results
        .filter((result) => result.status === "rejected")
        .map((result) => result.reason);
      if (errors.length === 1) throw errors[0];
      if (errors.length > 1) {
        throw new AggregateError(errors, "Translation manager cleanup failed.");
      }
    });

    return closePromise;
  }

  return {
    start,
    close,
    preflight,
    submitPaths,
    refresh,
    reconcile,
    decorateVideos,
    isBusyPath,
    snapshot: () => cachedSnapshot
  };
}
