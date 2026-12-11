import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import path from "node:path";

const stylesPath = path.resolve("src/client/styles.css");
const appPath = path.resolve("src/client/App.jsx");

test("destructive and path actions live behind a card menu that appears on hover or keyboard focus", async () => {
  const [css, app] = await Promise.all([
    fs.readFile(stylesPath, "utf8"),
    fs.readFile(appPath, "utf8")
  ]);

  assert.match(css, /@media \(hover: hover\)\s*\{[\s\S]*\.cardMenu\s*\{[^}]*opacity:\s*0;/s);
  assert.match(css, /\.videoCard:hover \.cardMenu,\s*\.videoCard:focus-within \.cardMenu,\s*\.cardMenu\.open\s*\{[^}]*opacity:\s*1;/s);
  assert.match(css, /\.folderTileFooter\s*\{[^}]*opacity:\s*0;/s);
  assert.match(css, /\.folderTile:hover \.folderTileFooter,\s*\.folderTile:focus-within \.folderTileFooter,[^{]*\{[^}]*opacity:\s*1;/s);
  assert.match(css, /\.cardMenuList button\.danger\s*\{[^}]*border-top:/s);
  assert.match(app, /aria-haspopup="menu"/);
  assert.match(app, /event\.key === "Escape"/);
});

test("selection and save controls stay out of the way until needed", async () => {
  const css = await fs.readFile(stylesPath, "utf8");

  assert.match(css, /@media \(hover: hover\)\s*\{\s*\.selectControl,\s*\.favoriteButton:not\(\.active\),\s*\.cardMenu\s*\{[^}]*opacity:\s*0;/s);
  assert.match(css, /\.videoCard\.selected \.selectControl,\s*\.videoGrid\.selectionMode \.selectControl/s);
});

test("folder hover actions do not change tile layout", async () => {
  const css = await fs.readFile(stylesPath, "utf8");

  assert.match(css, /\.folderTile\s*\{[^}]*position:\s*relative;/s);
  assert.match(css, /\.folderTileFooter\s*\{[^}]*position:\s*absolute;/s);
  assert.doesNotMatch(css, /\.folderTile:hover \.folderTileFooter,\s*\.folderTile:focus-within \.folderTileFooter\s*\{[^}]*max-height:/s);
  assert.doesNotMatch(css, /\.folderTile:hover \.folderTileFooter,\s*\.folderTile:focus-within \.folderTileFooter\s*\{[^}]*margin-top:/s);
});

test("bulk actions and move dialog have stable visual affordances without drag controls", async () => {
  const css = await fs.readFile(stylesPath, "utf8");

  assert.match(css, /\.bulkActionBar\s*\{[^}]*position:\s*sticky;/s);
  assert.match(css, /\.moveDialog\s*\{[^}]*max-width:/s);
  assert.match(css, /\.destinationButton\s*\{[^}]*min-height:/s);
  assert.doesNotMatch(css, /dragHandle/);
  assert.doesNotMatch(css, /dropTarget/);
  assert.doesNotMatch(css, /dragGlyph/);
});

test("translation tags distinguish every visible status", async () => {
  const css = await fs.readFile(stylesPath, "utf8");

  assert.match(css, /\.translationTag\s*\{[^}]*display:\s*inline-flex;/s);
  for (const status of ["unsupported", "queued", "translating", "translated", "failed"]) {
    assert.match(css, new RegExp(`\\.translationTag\\.${status}\\s*\\{[^}]+\\}`, "s"));
  }
});

test("translated videos use a thumbnail badge instead of a repeated text tag", async () => {
  const [css, app] = await Promise.all([
    fs.readFile(stylesPath, "utf8"),
    fs.readFile(appPath, "utf8")
  ]);

  assert.match(css, /\.subtitleBadge\s*\{[^}]*position:\s*absolute;/s);
  assert.match(app, /video\.translationStatus === "translated" && <span className="subtitleBadge">SUB<\/span>/);
  assert.match(app, /const tag = video\.translationStatus === "translated" \? "" : translationTag\(video\);/);
});

test("transient notices render as dismissible toasts", async () => {
  const [css, app] = await Promise.all([
    fs.readFile(stylesPath, "utf8"),
    fs.readFile(appPath, "utf8")
  ]);

  assert.match(css, /\.pageNotice\s*\{[^}]*position:\s*fixed;/s);
  assert.match(app, /aria-label="Dismiss notification"/);
  assert.match(app, /pageNotice\.tone === "error" \|\| pageNotice\.tone === "warning"\) return undefined;/);
});

test("translation-busy cards keep selection available and visibly disable path actions", async () => {
  const [css, app] = await Promise.all([
    fs.readFile(stylesPath, "utf8"),
    fs.readFile(appPath, "utf8")
  ]);

  assert.match(css, /\.videoCard\.translationBusy \.moveButton:disabled,[\s\S]*\.videoCard\.translationBusy \.renameButton:disabled,[\s\S]*\.videoCard\.translationBusy \.removeButton:disabled\s*\{[^}]*cursor:\s*not-allowed;/s);
  assert.match(app, /const pathActionsDisabled = busy \|\| translationBusy;/);
  assert.match(app, /className=\{\[[\s\S]*translationBusy \? "translationBusy" : ""/s);
  assert.doesNotMatch(app, /className="selectControl"[\s\S]{0,250}disabled=\{[^}]*translationBusy/);
});

test("bulk translation posts eligible IDs, reports API categories, and refreshes from live events", async () => {
  const app = await fs.readFile(appPath, "utf8");

  assert.match(app, /fetch\("\/api\/batch\/translate"/);
  assert.match(app, /body:\s*JSON\.stringify\(\{ ids: eligibleIds[, }]/);
  assert.match(app, /Queued \$\{body\.queued\?\.length \|\| 0\}/);
  assert.match(app, /Skipped \$\{body\.skippedTranslated\?\.length \|\| 0\} translated/);
  assert.match(app, /Skipped \$\{body\.skippedUnsupported\?\.length \|\| 0\} unsupported/);
  assert.match(app, /Skipped \$\{body\.skippedDuplicate\?\.length \|\| 0\} busy/);
  assert.match(app, /Failed \$\{body\.failures\?\.length \|\| 0\}/);
  assert.match(app, /onTranslationUpdate:\s*refreshTranslationState/);
  assert.match(app, /onTranslationIdle:\s*refreshTranslationState/);
  assert.match(app, /onTranslationError:\s*\(payload\) => \{\s*setPageNotice\(\{ message: payload\.message \|\| "Translation failed\.", tone: "error" \}\);\s*\}/s);
  assert.match(app, /onTranslationRuntime:\s*\(payload\) => \{[\s\S]*payload\.action === "reused"\s*\? "Reusing"\s*: payload\.action === "remote" \? "Using" : "Started"[\s\S]*setPageNotice/s);
  assert.match(app, /\{pageNotice\.message && <div className=\{`pageNotice \$\{pageNotice\.tone\}`\}/);
});

test("an open move dialog rechecks refreshed translation state before submitting", async () => {
  const app = await fs.readFile(appPath, "utf8");

  assert.match(app, /const moveRequestTranslationBusy = useMemo\(\(\) => \{[\s\S]*moveRequest\.ids\.some\(\(id\) => isTranslationBusy\(videosById\.get\(id\)\)\)[\s\S]*\}, \[moveRequest, state\]\);/s);
  assert.match(app, /async function submitMoveDestination\(targetDir\) \{\s*if \(!moveRequest\) return;\s*if \(moveRequestTranslationBusy\) \{[\s\S]*return;\s*\}/s);
  assert.match(app, /<MoveDialog[\s\S]*busy=\{batchAction === "move" \|\| Boolean\(movingKey\) \|\| moveRequestTranslationBusy\}/s);
});
