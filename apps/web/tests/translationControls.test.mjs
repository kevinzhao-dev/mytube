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
