import test from "node:test";
import assert from "node:assert/strict";
import { createScanEventBroker, formatSseEvent } from "../src/server/scanEvents.mjs";

test("scan event broker publishes typed events to every subscriber", () => {
  const broker = createScanEventBroker();
  const first = [];
  const second = [];

  const unsubscribeFirst = broker.subscribe((event) => first.push(event));
  broker.subscribe((event) => second.push(event));

  broker.publish("scan:complete", { accepted: 2 });

  assert.deepEqual(first, [{ type: "scan:complete", payload: { accepted: 2 } }]);
  assert.deepEqual(second, [{ type: "scan:complete", payload: { accepted: 2 } }]);

  unsubscribeFirst();
  broker.publish("scan:start", { reason: "manual" });

  assert.deepEqual(first, [{ type: "scan:complete", payload: { accepted: 2 } }]);
  assert.deepEqual(second, [
    { type: "scan:complete", payload: { accepted: 2 } },
    { type: "scan:start", payload: { reason: "manual" } }
  ]);
});

test("formatSseEvent renders event and JSON payload lines", () => {
  assert.equal(
    formatSseEvent("scan:error", { message: "failed" }),
    "event: scan:error\ndata: {\"message\":\"failed\"}\n\n"
  );
});

test("scan event broker preserves all translation event types and payloads", () => {
  const broker = createScanEventBroker();
  const events = [];
  broker.subscribe((event) => events.push(event));

  broker.publish("translation:update", { inputPath: "/library/clip.mp4", status: "translating" });
  broker.publish("translation:error", { message: "runner failed" });
  broker.publish("translation:idle", {});

  assert.deepEqual(events, [
    { type: "translation:update", payload: { inputPath: "/library/clip.mp4", status: "translating" } },
    { type: "translation:error", payload: { message: "runner failed" } },
    { type: "translation:idle", payload: {} }
  ]);
});
