import test from "node:test";
import assert from "node:assert/strict";
import { createLibraryEventSubscriber } from "../src/client/liveEvents.js";

class FakeEventSource {
  static instances = [];

  constructor(url) {
    this.url = url;
    this.listeners = new Map();
    this.closed = false;
    FakeEventSource.instances.push(this);
  }

  addEventListener(type, listener) {
    this.listeners.set(type, listener);
  }

  emit(type, payload) {
    this.listeners.get(type)?.({ data: JSON.stringify(payload) });
  }

  close() {
    this.closed = true;
  }
}

test("library event subscriber routes scan lifecycle events", () => {
  FakeEventSource.instances = [];
  const completed = [];
  const started = [];
  const errors = [];
  const connected = [];
  const subscriber = createLibraryEventSubscriber({
    EventSourceImpl: FakeEventSource,
    onConnected: (payload) => connected.push(payload),
    onScanComplete: (payload) => completed.push(payload),
    onScanStart: (payload) => started.push(payload),
    onScanError: (payload) => errors.push(payload)
  });
  const source = FakeEventSource.instances[0];

  assert.equal(source.url, "/api/events");

  source.emit("connected", { ok: true });
  source.emit("scan:start", { reason: "watch" });
  source.emit("scan:complete", { scan: { accepted: 3 } });
  source.emit("scan:error", { message: "failed" });
  subscriber.close();

  assert.deepEqual(connected, [{ ok: true }]);
  assert.deepEqual(started, [{ reason: "watch" }]);
  assert.deepEqual(completed, [{ scan: { accepted: 3 } }]);
  assert.deepEqual(errors, [{ message: "failed" }]);
  assert.equal(source.closed, true);
});

test("library event subscriber keeps routing translation lifecycle events after an error", () => {
  FakeEventSource.instances = [];
  const updates = [];
  const errors = [];
  const runtime = [];
  const idle = [];
  const subscriber = createLibraryEventSubscriber({
    EventSourceImpl: FakeEventSource,
    onTranslationUpdate: (payload) => updates.push(payload),
    onTranslationError: (payload) => errors.push(payload),
    onTranslationRuntime: (payload) => runtime.push(payload),
    onTranslationIdle: (payload) => idle.push(payload)
  });
  const source = FakeEventSource.instances[0];

  source.emit("translation:update", { inputPath: "/library/clip.mp4", status: "queued" });
  source.emit("translation:error", { message: "model unavailable" });
  source.emit("translation:runtime", {
    action: "reused",
    model: "qwen3.8-27b-local",
    baseUrl: "http://127.0.0.1:18081/v1"
  });
  source.emit("translation:update", { inputPath: "/library/clip.mp4", status: "translating" });
  source.emit("translation:idle", {});

  assert.deepEqual(updates, [
    { inputPath: "/library/clip.mp4", status: "queued" },
    { inputPath: "/library/clip.mp4", status: "translating" }
  ]);
  assert.deepEqual(errors, [{ message: "model unavailable" }]);
  assert.deepEqual(runtime, [{
    action: "reused",
    model: "qwen3.8-27b-local",
    baseUrl: "http://127.0.0.1:18081/v1"
  }]);
  assert.deepEqual(idle, [{}]);
  assert.equal(source.closed, false);

  subscriber.close();
});
