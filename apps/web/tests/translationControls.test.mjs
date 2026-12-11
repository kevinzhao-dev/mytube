import assert from "node:assert/strict";
import path from "node:path";
import test, { after } from "node:test";
import { fileURLToPath } from "node:url";
import React from "react";
import { renderToStaticMarkup } from "react-dom/server";
import { createServer } from "vite";

const testDir = path.dirname(fileURLToPath(import.meta.url));
const appRoot = path.resolve(testDir, "..");
const vite = await createServer({
  root: appRoot,
  appType: "custom",
  logLevel: "silent",
  server: { middlewareMode: true }
});
const appModule = await vite.ssrLoadModule("/src/client/App.jsx");

after(async () => {
  await vite.close();
});

test("video section always exposes a primary translate-eligible action", () => {
  assert.equal(typeof appModule.VideoSectionActions, "function");

  const html = renderToStaticMarkup(React.createElement(appModule.VideoSectionActions, {
    itemCount: 5,
    eligibleCount: 2,
    allVisibleSelected: false,
    batchAction: "",
    onTranslateEligible() {},
    onToggleSelectAll() {}
  }));

  assert.match(html, />Translate eligible \(2\)</);
  assert.match(html, /aria-label="Translate 2 eligible videos"/);
  assert.match(html, />Select all</);
});

test("video cards label the selection control instead of showing an unexplained checkbox", () => {
  assert.equal(typeof appModule.VideoSelectControl, "function");

  const html = renderToStaticMarkup(React.createElement(appModule.VideoSelectControl, {
    fileName: "ready.mp4",
    selected: false,
    disabled: false,
    onChange() {}
  }));

  assert.match(html, /aria-label="Select ready\.mp4"/);
  assert.match(html, /<span>Select<\/span>/);
});

test("card timestamps read as relative time", () => {
  const now = Date.parse("2026-10-11T12:00:00Z");

  assert.equal(appModule.formatRelativeTime("2026-10-11T11:59:30Z", now), "just now");
  assert.equal(appModule.formatRelativeTime("2026-10-11T09:00:00Z", now), "3 hours ago");
  assert.equal(appModule.formatRelativeTime("2026-10-10T12:00:00Z", now), "yesterday");
  assert.equal(appModule.formatRelativeTime("2026-09-20T12:00:00Z", now), "3 weeks ago");
  assert.equal(appModule.formatRelativeTime(null, now), "Unknown time");
});

test("card actions collapse into a labelled menu trigger", () => {
  const html = renderToStaticMarkup(React.createElement(appModule.CardActionMenu, {
    label: "More actions for ready.mp4",
    disabled: false,
    items: [{ key: "rename", className: "renameButton", label: "Rename", onSelect() {} }]
  }));

  assert.match(html, /aria-label="More actions for ready\.mp4"/);
  assert.match(html, /aria-haspopup="menu"/);
  assert.match(html, /aria-expanded="false"/);
  assert.doesNotMatch(html, />Rename</);
});
