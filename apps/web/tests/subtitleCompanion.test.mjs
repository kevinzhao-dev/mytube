import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { readTranslationFileState } from "../src/server/subtitleCompanion.mjs";

test("readTranslationFileState recognizes MP4 and a regular same-stem SRT", async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), "mytube-subtitle-"));
  const video = path.join(root, "Clip.MP4");
  await fs.writeFile(video, "video");
  await fs.writeFile(path.join(root, "Clip.srt"), "subtitle");

  assert.deepEqual(await readTranslationFileState(video), {
    translationEligible: true,
    hasSubtitle: true,
    subtitlePath: path.join(root, "Clip.srt")
  });
});

test("readTranslationFileState marks non-MP4 video formats unsupported", async () => {
  const state = await readTranslationFileState("/library/clip.mkv", {
    stat: async () => ({ isFile: () => false })
  });
  assert.equal(state.translationEligible, false);
  assert.equal(state.hasSubtitle, false);
});
