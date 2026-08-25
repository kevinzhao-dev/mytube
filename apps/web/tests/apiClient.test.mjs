import test from "node:test";
import assert from "node:assert/strict";
import { readApiJson } from "../src/client/apiClient.js";

function fakeResponse({ ok = true, status = 200, contentType = "application/json", body = "{}" } = {}) {
  return {
    ok,
    status,
    headers: {
      get(name) {
        return name.toLowerCase() === "content-type" ? contentType : "";
      }
    },
    async json() {
      return JSON.parse(body);
    },
    async text() {
      return body;
    }
  };
}

test("readApiJson reports unavailable API routes without exposing HTML parse errors", async () => {
  const response = fakeResponse({
    ok: false,
    status: 404,
    contentType: "text/html; charset=utf-8",
    body: "<!DOCTYPE html><pre>Cannot POST /api/favorite</pre>"
  });

  await assert.rejects(
    () => readApiJson(response, "Favorite update failed."),
    /Server API is unavailable/
  );
});

test("readApiJson returns JSON bodies and forwards API error messages", async () => {
  await assert.rejects(
    () => readApiJson(fakeResponse({ ok: false, status: 404, body: "{\"error\":\"Video not found.\"}" }), "Request failed."),
    /Video not found/
  );

  const body = await readApiJson(fakeResponse({ body: "{\"ok\":true}" }), "Request failed.");
  assert.deepEqual(body, { ok: true });
});
