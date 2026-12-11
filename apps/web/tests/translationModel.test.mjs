import test from "node:test";
import assert from "node:assert/strict";
import {
  isTranslationBusy,
  partitionTranslationSelection,
  translationTag
} from "../src/client/translationModel.js";

test("translationTag maps each visible queue state and hides idle videos", () => {
  assert.equal(translationTag({ translationStatus: "unsupported" }), "Unsupported");
  assert.equal(translationTag({ translationStatus: "queued" }), "Queued");
  assert.equal(translationTag({ translationStatus: "translating" }), "Translating");
  assert.equal(translationTag({ translationStatus: "translated" }), "Translated");
  assert.equal(translationTag({ translationStatus: "failed" }), "Failed");
  assert.equal(translationTag({ translationStatus: null }), "");
  assert.equal(translationTag({ translationStatus: "unexpected" }), "");
});

test("isTranslationBusy recognizes queued and translating only", () => {
  assert.equal(isTranslationBusy({ translationStatus: "queued" }), true);
  assert.equal(isTranslationBusy({ translationStatus: "translating" }), true);
  assert.equal(isTranslationBusy({ translationStatus: "failed" }), false);
  assert.equal(isTranslationBusy({ translationStatus: "translated" }), false);
  assert.equal(isTranslationBusy({ translationStatus: "unsupported" }), false);
  assert.equal(isTranslationBusy({ translationStatus: null }), false);
});

test("partitionTranslationSelection keeps only idle and failed MP4 videos eligible", () => {
  const result = partitionTranslationSelection(
    ["ready", "translated", "unsupported", "queued", "translating", "failed"],
    [
      { id: "ready", translationStatus: null },
      { id: "translated", translationStatus: "translated" },
      { id: "unsupported", translationStatus: "unsupported" },
      { id: "queued", translationStatus: "queued" },
      { id: "translating", translationStatus: "translating" },
      { id: "failed", translationStatus: "failed" }
    ]
  );

  assert.deepEqual(result, {
    eligibleIds: ["ready", "failed"],
    skippedIds: ["translated", "unsupported", "queued", "translating"]
  });
});

test("partitionTranslationSelection deduplicates IDs and skips missing videos", () => {
  const result = partitionTranslationSelection(["ready", "ready", "missing", ""], [
    { id: "ready", translationStatus: null }
  ]);

  assert.deepEqual(result, {
    eligibleIds: ["ready"],
    skippedIds: ["missing"]
  });
});

test("retranslation includes translated MP4s but skips busy and unsupported videos", () => {
  assert.deepEqual(partitionTranslationSelection(
    ["done", "queued", "running", "unsupported", "ready", "failed"],
    [
      { id: "done", translationStatus: "translated" },
      { id: "queued", translationStatus: "queued" },
      { id: "running", translationStatus: "translating" },
      { id: "unsupported", translationStatus: "unsupported" },
      { id: "ready", translationStatus: null },
      { id: "failed", translationStatus: "failed" }
    ],
    { retranslate: true }
  ), { eligibleIds: ["done", "ready", "failed"], skippedIds: ["queued", "running", "unsupported"] });
});
