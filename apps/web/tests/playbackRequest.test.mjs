import test from "node:test";
import assert from "node:assert/strict";
import { buildPlayRequestBody } from "../src/client/playbackRequest.js";

test("automatic audio is resolved by the server at playback time", () => {
  assert.equal(buildPlayRequestBody("video-1", { mute: null }).mute, "auto");
});

test("buildPlayRequestBody forwards mute, latest sort state, and recursive mode", () => {
  assert.deepEqual(buildPlayRequestBody("video-1", { mute: true, sortOrder: "latest", recursive: true }), {
    id: "video-1",
    mute: true,
    latest: true,
    recursive: true
  });
});

test("buildPlayRequestBody omits latest mode when sorting by name", () => {
  assert.deepEqual(buildPlayRequestBody("video-1", { mute: false, sortOrder: "name" }), {
    id: "video-1",
    mute: false,
    latest: false,
    recursive: false
  });
});
