import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { scanLibrary } from "../src/server/scanner.mjs";

test("scanLibrary indexes accepted direct folders and excludes unsafe paths", async () => {
  const tempRoot = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-"));
  await fs.mkdir(path.join(tempRoot, "Series", "Nested"), { recursive: true });
  await fs.writeFile(path.join(tempRoot, "root.mp4"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "Series", "episode.mkv"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "Series", "Nested", "deep.mp4"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "translated.mp4"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "translated.srt"), "subtitle");
  await fs.writeFile(path.join(tempRoot, "unsupported.mkv"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "unsafe 17歲.mp4"), "not a real video");
  await fs.writeFile(path.join(tempRoot, "download.crdownload"), "partial");

  const index = await scanLibrary({
    libraryRoot: tempRoot,
    indexPath: path.join(tempRoot, "index.json"),
    thumbnailDir: path.join(tempRoot, "thumbs"),
    mediaTools: {
      probeDuration: async () => null,
      generateSnapshot: async () => false
    }
  });

  assert.equal(index.videos.length, 5);
  assert.equal(index.scan.accepted, 5);
  assert.equal(index.scan.excluded, 1);
  assert.equal(index.scan.skipped >= 1, true);
  assert.deepEqual(index.folders.map((folder) => folder.relativePath).sort(), ["Series", "Series/Nested"]);
  const translated = index.videos.find((video) => video.fileName === "translated.mp4");
  const unsupported = index.videos.find((video) => video.fileName === "unsupported.mkv");
  assert.deepEqual(
    { translationEligible: translated.translationEligible, hasSubtitle: translated.hasSubtitle },
    { translationEligible: true, hasSubtitle: true }
  );
  assert.deepEqual(
    { translationEligible: unsupported.translationEligible, hasSubtitle: unsupported.hasSubtitle },
    { translationEligible: false, hasSubtitle: false }
  );
});
