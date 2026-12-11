const TRANSLATION_LABELS = Object.freeze({
  unsupported: "Unsupported",
  queued: "Queued",
  translating: "Translating",
  translated: "Translated",
  failed: "Failed"
});

export function isTranslationBusy(video) {
  return video?.translationStatus === "queued" || video?.translationStatus === "translating";
}

export function translationTag(video) {
  return TRANSLATION_LABELS[video?.translationStatus] || "";
}

export function partitionTranslationSelection(ids, videos, { retranslate = false } = {}) {
  const videosById = new Map((videos || []).map((video) => [video?.id, video]));
  const eligibleIds = [];
  const skippedIds = [];
  const seen = new Set();

  for (const id of ids || []) {
    if (typeof id !== "string" || !id || seen.has(id)) continue;
    seen.add(id);
    const video = videosById.get(id);
    const status = video?.translationStatus;
    if (video && video.translationEligible !== false && (status == null || status === "failed" || (retranslate && status === "translated"))) {
      eligibleIds.push(id);
    } else {
      skippedIds.push(id);
    }
  }

  return { eligibleIds, skippedIds };
}
