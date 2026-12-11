import fs from "node:fs/promises";
import path from "node:path";
import {
  captureLibraryContainment,
  TranslationContainmentError
} from "./filesystemContainment.mjs";
import { readIndex } from "./indexStore.mjs";
import { isInsideRoot } from "./paths.mjs";
import { readTranslationFileState } from "./subtitleCompanion.mjs";

function normalizeVideoIds(value) {
  if (!Array.isArray(value)) return [];
  const ids = [];
  const seen = new Set();
  for (const rawId of value) {
    if (typeof rawId !== "string") continue;
    const id = rawId.trim();
    if (!id || seen.has(id)) continue;
    seen.add(id);
    ids.push(id);
  }
  return ids;
}

function idForPath(idsByPath, inputPath) {
  if (typeof inputPath !== "string") return null;
  return idsByPath.get(path.resolve(inputPath)) ?? null;
}

function containmentErrorResponse(res, error, id) {
  const status = error.category === "input_outside_library" ? 400 : 409;
  return res.status(status).json({
    error: error.message,
    category: error.category,
    ...(id ? { id } : {})
  });
}

export function createBatchTranslateHandler({
  indexPath,
  libraryRoot,
  submitPaths,
  readIndexFn = readIndex,
  readTranslationFileStateFn = readTranslationFileState,
  captureLibraryContainmentFn = captureLibraryContainment,
  statFn = fs.stat,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function batchTranslateHandler(req, res) {
    const retranslate = req.body?.retranslate === true;
    const ids = normalizeVideoIds(req.body?.ids);
    if (!ids.length) {
      return res.status(400).json({ error: "At least one video ID is required." });
    }

    const initialIndex = await readIndexFn(indexPath);
    const initialVideosById = new Map(initialIndex.videos.map((video) => [video.id, video]));
    const missingIds = ids.filter((id) => !initialVideosById.has(id));
    if (missingIds.length) {
      return res.status(404).json({
        error: "Some videos were not found. Refresh the library and try again.",
        missingIds
      });
    }
    for (const id of ids) {
      if (!isInsideRoot(libraryRoot, initialVideosById.get(id).absolutePath)) {
        return res.status(400).json({
          error: "Video path is outside the active library root.",
          category: "input_outside_library",
          id
        });
      }
    }

    const initialPathsById = new Map(
      ids.map((id) => [id, path.resolve(initialVideosById.get(id).absolutePath)])
    );
    const reservations = ids.map((id) => ({
      path: initialVideosById.get(id).absolutePath,
      recursive: false
    }));

    return withPathReservations(reservations, async () => {
      const index = await readIndexFn(indexPath);
      const videosById = new Map(index.videos.map((video) => [video.id, video]));
      const refreshedMissingIds = ids.filter((id) => !videosById.has(id));
      if (refreshedMissingIds.length) {
        return res.status(404).json({
          error: "Some videos were not found. Refresh the library and try again.",
          missingIds: refreshedMissingIds
        });
      }

      const skippedTranslated = [];
      const skippedUnsupported = [];
      const eligibleVideos = [];
      const containmentContracts = [];
      for (const id of ids) {
        const video = videosById.get(id);
        if (!isInsideRoot(libraryRoot, video.absolutePath)) {
          return res.status(400).json({
            error: "Video path is outside the active library root.",
            category: "input_outside_library",
            id
          });
        }
        if (path.resolve(video.absolutePath) !== initialPathsById.get(id)) {
          return res.status(409).json({
            error: "Video changed or moved. Refresh the library and try again.",
            category: "input_changed",
            id
          });
        }
        let videoStats;
        try {
          videoStats = await statFn(video.absolutePath);
        } catch (error) {
          if (error?.code !== "ENOENT") throw error;
        }
        if (!videoStats?.isFile()) {
          return res.status(409).json({
            error: "Video changed or moved. Refresh the library and try again.",
            category: "input_changed",
            id
          });
        }
        const fileState = await readTranslationFileStateFn(video.absolutePath);
        if (!fileState.translationEligible) {
          skippedUnsupported.push(id);
        } else if (fileState.hasSubtitle && !retranslate) {
          skippedTranslated.push(id);
        } else {
          try {
            containmentContracts.push(await captureLibraryContainmentFn({
              libraryRoot,
              inputPath: video.absolutePath
            }));
          } catch (error) {
            if (error instanceof TranslationContainmentError || error?.category) {
              return containmentErrorResponse(res, error, id);
            }
            throw error;
          }
          eligibleVideos.push(video);
        }
      }

      let submission = { queuedPaths: [], duplicatePaths: [], failures: [] };
      if (eligibleVideos.length) {
        try {
          submission = await submitPaths(
            eligibleVideos.map((video) => video.absolutePath),
            { containmentContracts, ...(retranslate ? { retranslate: true } : {}) }
          );
        } catch (error) {
          if (error instanceof TranslationContainmentError || error?.category) {
            return containmentErrorResponse(res, error);
          }
          const body = { error: error?.message || "Translation submission failed." };
          if (Array.isArray(error?.preflightErrors)) {
            body.preflightErrors = error.preflightErrors;
            return res.status(503).json(body);
          }
          return res.status(500).json(body);
        }
      }

      const idsByPath = new Map(
        eligibleVideos.map((video) => [path.resolve(video.absolutePath), video.id])
      );
      const queued = submission.queuedPaths
        .map((inputPath) => idForPath(idsByPath, inputPath))
        .filter(Boolean);
      const skippedDuplicate = submission.duplicatePaths
        .map((inputPath) => idForPath(idsByPath, inputPath))
        .filter(Boolean);
      const failures = submission.failures.flatMap((failure) => {
        const id = idForPath(idsByPath, failure?.path);
        return id ? [{
          id,
          error: failure?.error || "Translation submission failed.",
          ...(failure?.category ? { category: failure.category } : {})
        }] : [];
      });

      return res.json({
        ok: failures.length === 0,
        queued,
        skippedTranslated,
        skippedUnsupported,
        skippedDuplicate,
        ...(failures.length ? { failures } : {})
      });
    });
  };
}
