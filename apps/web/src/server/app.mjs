import express from "express";
import { execFile } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { promisify } from "node:util";
import { resolveLibraryRoot, resolvePlayerCommand } from "./config.mjs";
import { formatBytes } from "./format.mjs";
import { buildFolderView, findVideo, readIndex } from "./indexStore.mjs";
import { createLibraryWatcher } from "./libraryWatcher.mjs";
import { requireLoopbackRequest } from "./loopbackSecurity.mjs";
import { assertContainedDirectory, fromRelativePath, isInsideRoot, toRelativePath } from "./paths.mjs";
import { isSupportedVideo, scanLibrary, stableVideoId } from "./scanner.mjs";
import { createScanEventBroker, formatSseEvent } from "./scanEvents.mjs";
import { launchPlayer } from "./playback.mjs";
import { detectAudioOutput } from "./audioOutput.mjs";
import { readTranslationFileState, subtitleCompanionPath } from "./subtitleCompanion.mjs";
import { createBatchTranslateHandler } from "./translationApi.mjs";
import { createTranslationManager } from "./translationManager.mjs";
import { mergeUserStateIntoVideos, moveVideoState, readUserState, recordDeletions, recordPlayback, setFavorite, setKept, summarizeDeletions } from "./userStateStore.mjs";

const INDEX_PATH = path.resolve("data/index.json");
const THUMBNAIL_DIR = path.resolve(".cache/thumbnails");
const USER_STATE_PATH = path.resolve("data/user-state.json");
const execFileAsync = promisify(execFile);
export const DEFAULT_BROWSER_RESOURCE_CLOSE_TIMEOUT_MS = 19_000;

function promiseWithDeadline(promise, timeoutMs, message) {
  let timer;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(message)), timeoutMs);
  });
  return Promise.race([Promise.resolve(promise), timeout])
    .finally(() => clearTimeout(timer));
}

function isSameOrDescendant(ancestorPath, candidatePath) {
  const relative = path.relative(ancestorPath, candidatePath);
  return relative === "" || (
    relative !== ".."
    && !relative.startsWith(`..${path.sep}`)
    && !path.isAbsolute(relative)
  );
}

function reservationsConflict(first, second) {
  if (first.path === second.path) return true;
  if (first.recursive && isSameOrDescendant(first.path, second.path)) return true;
  return second.recursive && isSameOrDescendant(second.path, first.path);
}

export function createPathOperationCoordinator() {
  const active = new Set();
  const waiting = [];

  function conflicts(firstReservations, secondReservations) {
    return firstReservations.some((first) => (
      secondReservations.some((second) => reservationsConflict(first, second))
    ));
  }

  function drain() {
    for (let index = 0; index < waiting.length;) {
      const entry = waiting[index];
      const conflictsActive = [...active].some((activeEntry) => (
        conflicts(entry.reservations, activeEntry.reservations)
      ));
      const conflictsEarlier = waiting.slice(0, index).some((earlier) => (
        conflicts(entry.reservations, earlier.reservations)
      ));
      if (conflictsActive || conflictsEarlier) {
        index += 1;
        continue;
      }

      waiting.splice(index, 1);
      active.add(entry);
      Promise.resolve()
        .then(entry.operation)
        .then(entry.resolve, entry.reject)
        .finally(() => {
          active.delete(entry);
          drain();
        });
    }
  }

  function run(reservations, operation) {
    const normalized = reservations.map((reservation) => ({
      path: path.resolve(reservation.path),
      recursive: reservation.recursive === true
    }));
    return new Promise((resolve, reject) => {
      waiting.push({ reservations: normalized, operation, resolve, reject });
      drain();
    });
  }

  return { run };
}

export async function readStorageStats(targetPath) {
  try {
    const stats = await fs.promises.statfs(targetPath);
    const total = stats.blocks * stats.bsize;
    const available = stats.bavail * stats.bsize;
    const used = total - (stats.bfree * stats.bsize);
    return {
      total,
      used,
      available,
      totalLabel: formatBytes(total),
      usedLabel: formatBytes(used),
      availableLabel: formatBytes(available)
    };
  } catch {
    return null;
  }
}

export function createStateHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  getActiveScan = () => null,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  getWatcherStatus = () => ({ enabled: false, running: false, error: null }),
  getStorageStats = () => readStorageStats(libraryRoot),
  userStatePath = USER_STATE_PATH,
  readUserStateFn = readUserState,
  decorateVideos = (videos) => videos
}) {
  return async function stateHandler(req, res) {
    let index = await readIndex(indexPath);
    const missingTranslationMetadata = Array.isArray(index.videos)
      && index.videos.some((video) => (
        typeof video.translationEligible !== "boolean"
        || typeof video.hasSubtitle !== "boolean"
      ));
    if (!index.libraryRoot || index.libraryRoot !== libraryRoot || missingTranslationMetadata) {
      const activeScan = getActiveScan();
      index = activeScan ? await activeScan : await runScan();
    }
    const userState = await readUserStateFn(userStatePath);
    const dir = typeof req.query?.dir === "string" ? req.query.dir : ".";
    const recursive = req.query?.recursive === "true" || req.query?.recursive === "1";
    const view = buildFolderView(index, dir, { recursive });
    let storage = null;
    try {
      storage = await getStorageStats();
    } catch {
      storage = null;
    }
    const visibleVideos = mergeUserStateIntoVideos(view.videos, userState);
    const allVideos = mergeUserStateIntoVideos(index.videos, userState);
    const deletionSummary = summarizeDeletions(userState.deletions);
    return res.json({
      ...view,
      videos: decorateVideos(visibleVideos),
      allVideos: decorateVideos(allVideos),
      allFolders: index.folders,
      watcher: getWatcherStatus(),
      storage,
      deletions: {
        ...deletionSummary,
        totalLabel: formatBytes(deletionSummary.totalBytes),
        recentLabel: formatBytes(deletionSummary.recentBytes)
      }
    });
  };
}

export function createEventsHandler({ broker, activeResponses }) {
  return function eventsHandler(req, res) {
    res.setHeader("Content-Type", "text/event-stream");
    res.setHeader("Cache-Control", "no-cache, no-transform");
    res.setHeader("Connection", "keep-alive");
    if (typeof res.flushHeaders === "function") res.flushHeaders();

    const send = (event) => {
      res.write(formatSseEvent(event.type, event.payload));
    };
    const unsubscribe = broker.subscribe(send);

    activeResponses?.add(res);
    let closed = false;
    const close = () => {
      if (closed) return;
      closed = true;
      activeResponses?.delete(res);
      unsubscribe();
    };

    res.write(formatSseEvent("connected", { ok: true }));
    req.on("close", close);
    if (typeof res.on === "function") res.on("close", close);
  };
}

function parsePlaybackOptions(body = {}) {
  return {
    mute: body.mute !== false,
    latest: body.latest === true,
    recursive: body.recursive === true
  };
}

export function createPlayHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  userStatePath = USER_STATE_PATH,
  playerCommand = "pp",
  getAudioOutput = detectAudioOutput,
  launch = (videoPath, options) => launchPlayer(videoPath, playerCommand, process.platform, undefined, options),
  recordPlaybackState = (id) => recordPlayback(userStatePath, id)
}) {
  return async function playHandler(req, res) {
    const index = await readIndex(indexPath);
    const video = findVideo(index, req.body?.id);
    if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
    if (!isInsideRoot(libraryRoot, video.absolutePath)) {
      return res.status(400).json({ error: "Video path is outside the active library root." });
    }
    if (!fs.existsSync(video.absolutePath)) {
      return res.status(409).json({ error: "Video file changed or moved. Refresh the library and try again." });
    }
    const audioOutput = req.body?.mute === "auto" ? await getAudioOutput() : null;
    const playbackOptions = parsePlaybackOptions(audioOutput
      ? { ...req.body, mute: audioOutput.defaultMute !== false }
      : req.body);
    try {
      await launch(video.absolutePath, playbackOptions);
    } catch (error) {
      return res.status(500).json({ error: error.message || "Playback failed." });
    }
    try {
      await recordPlaybackState(video.id);
    } catch {
      // Playback succeeded; user-state persistence should not make launch look failed.
    }
    return res.json({ ok: true, ...(audioOutput ? { audioOutput } : {}) });
  };
}

export function createFavoriteHandler({
  indexPath = INDEX_PATH,
  userStatePath = USER_STATE_PATH,
  setFavoriteState = (id, favorite) => setFavorite(userStatePath, id, favorite)
}) {
  return async function favoriteHandler(req, res) {
    const index = await readIndex(indexPath);
    const video = findVideo(index, req.body?.id);
    if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
    const state = await setFavoriteState(video.id, Boolean(req.body?.favorite));
    return res.json({ ok: true, video: { id: video.id, ...state.videos[video.id] } });
  };
}

export function createKeepHandler({
  indexPath = INDEX_PATH,
  userStatePath = USER_STATE_PATH,
  setKeptState = (id, kept) => setKept(userStatePath, id, kept)
}) {
  return async function keepHandler(req, res) {
    const index = await readIndex(indexPath);
    const video = findVideo(index, req.body?.id);
    if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
    const state = await setKeptState(video.id, req.body?.kept !== false);
    const videoState = state.videos[video.id] || {};
    return res.json({ ok: true, video: { id: video.id, keptAt: videoState.keptAt || null } });
  };
}

async function recordDeletionHistory(recordDeletionState, videos) {
  if (!recordDeletionState) return;
  try {
    await recordDeletionState(videos);
  } catch {
    // The files are already in the Trash; stats persistence must not make removal look failed.
  }
}

export async function movePathToTrash(targetPath, {
  platform = process.platform,
  trashDir = path.join(os.homedir(), ".Trash"),
  runAppleScript = (script) => execFileAsync("osascript", ["-e", script])
} = {}) {
  if (platform !== "darwin") {
    throw new Error("Move to Trash is only supported on macOS.");
  }
  const script = `tell application "Finder" to delete POSIX file ${JSON.stringify(targetPath)}`;
  try {
    await runAppleScript(script);
  } catch {
    await movePathToTrashDirectory(targetPath, trashDir);
  }
}

async function uniqueTrashDestination(trashDir, baseName) {
  const extension = path.extname(baseName);
  const stem = extension ? baseName.slice(0, -extension.length) : baseName;
  for (let counter = 0; counter < 1000; counter += 1) {
    const suffix = counter === 0 ? "" : ` ${counter + 1}`;
    const candidate = path.join(trashDir, `${stem}${suffix}${extension}`);
    try {
      await fs.promises.lstat(candidate);
    } catch (error) {
      if (error.code === "ENOENT") return candidate;
      throw error;
    }
  }
  throw new Error("Unable to choose a unique Trash destination.");
}

async function movePathToTrashDirectory(targetPath, trashDir) {
  await fs.promises.mkdir(trashDir, { recursive: true });
  const destination = await uniqueTrashDestination(trashDir, path.basename(targetPath));
  await fs.promises.rename(targetPath, destination);
}

async function readTrashTargetStats(targetPath) {
  try {
    return await fs.promises.stat(targetPath);
  } catch (error) {
    if (error.code === "ENOENT") return null;
    throw error;
  }
}

async function findSubtitleCompanion(libraryRoot, videoPath) {
  const { hasSubtitle, subtitlePath } = await readTranslationFileState(videoPath);
  if (subtitlePath === videoPath || !isInsideRoot(libraryRoot, subtitlePath)) return null;
  return hasSubtitle ? subtitlePath : null;
}

async function assertDestinationAvailable(destinationPath) {
  const stats = await readTrashTargetStats(destinationPath);
  if (stats) throw new Error(`Destination already exists: ${path.basename(destinationPath)}`);
}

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

function findVideosByIds(index, ids) {
  const videosById = new Map(index.videos.map((video) => [video.id, video]));
  const videos = [];
  const missingIds = [];
  for (const id of ids) {
    const video = videosById.get(id);
    if (video) {
      videos.push(video);
    } else {
      missingIds.push(id);
    }
  }
  return { videos, missingIds };
}

async function revalidateReservedVideos(indexPath, expectedVideos) {
  const index = await readIndex(indexPath);
  const { videos, missingIds } = findVideosByIds(index, expectedVideos.map((video) => video.id));
  if (missingIds.length) return { videos: [], missingIds, changedVideo: null };
  const expectedPaths = new Map(
    expectedVideos.map((video) => [video.id, path.resolve(video.absolutePath)])
  );
  const changedVideo = videos.find((video) => (
    path.resolve(video.absolutePath) !== expectedPaths.get(video.id)
  )) ?? null;
  return { videos, missingIds: [], changedVideo };
}

function normalizeTargetDir(value) {
  const targetDir = typeof value === "string" && value.trim() ? value.trim() : ".";
  return targetDir === "" ? "." : targetDir;
}

function isUnsafeEntryName(value) {
  return !value || value === "." || value === ".." || value.includes("/") || value.includes("\\");
}

function normalizeVideoFileName(value, currentName) {
  const trimmed = typeof value === "string" ? value.trim() : "";
  if (isUnsafeEntryName(trimmed)) return "";
  const extension = path.extname(trimmed);
  const nextName = extension ? trimmed : `${trimmed}${path.extname(currentName)}`;
  return isSupportedVideo(nextName) ? nextName : "";
}

function normalizeFolderName(value) {
  const trimmed = typeof value === "string" ? value.trim() : "";
  return isUnsafeEntryName(trimmed) ? "" : trimmed;
}

async function assertDirectory(targetPath, errorMessage) {
  const stats = await readTrashTargetStats(targetPath);
  if (!stats) throw new Error(errorMessage);
  if (!stats.isDirectory()) throw new Error("Target path is not a folder.");
}

async function buildVideoMoveOperations({ libraryRoot, sourcePath, destinationPath }) {
  const subtitlePath = await findSubtitleCompanion(libraryRoot, sourcePath);
  const operations = [{ sourcePath, destinationPath }];
  if (subtitlePath) {
    operations.push({
      sourcePath: subtitlePath,
      destinationPath: subtitleCompanionPath(destinationPath)
    });
  }
  return operations;
}

async function assertMoveOperationsAvailable(libraryRoot, operations) {
  const destinationPaths = new Set();

  for (const operation of operations) {
    if (!isInsideRoot(libraryRoot, operation.sourcePath) || !isInsideRoot(libraryRoot, operation.destinationPath)) {
      throw new Error("File operation target is outside the active library root.");
    }
    if (path.resolve(operation.sourcePath) === path.resolve(operation.destinationPath)) {
      throw new Error("Source and destination are the same.");
    }
    const normalizedDestination = path.resolve(operation.destinationPath);
    if (destinationPaths.has(normalizedDestination)) {
      throw new Error(`Destination already exists: ${path.basename(operation.destinationPath)}`);
    }
    destinationPaths.add(normalizedDestination);
    await assertDestinationAvailable(operation.destinationPath);
  }
}

async function runMoveOperations(libraryRoot, operations) {
  for (const operation of operations) {
    await assertContainedDirectory(
      libraryRoot,
      path.dirname(operation.destinationPath),
      "Move destination folder does not exist."
    );
    await fs.promises.rename(operation.sourcePath, operation.destinationPath);
  }
}

async function moveVideoFileAndCompanion({ libraryRoot, sourcePath, destinationPath }) {
  const operations = await buildVideoMoveOperations({ libraryRoot, sourcePath, destinationPath });
  await assertMoveOperationsAvailable(libraryRoot, operations);
  await runMoveOperations(libraryRoot, operations);
  return operations;
}

const TRANSLATION_BUSY_ERROR = "Translation is queued or running. Wait for it to finish before moving or removing this item.";

function rejectBusyTranslation(res) {
  return res.status(409).json({ error: TRANSLATION_BUSY_ERROR });
}

export function createTrashHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = null,
  recordDeletionState = userStatePath ? (videos) => recordDeletions(userStatePath, videos) : null,
  moveToTrash = movePathToTrash,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function trashHandler(req, res) {
    const type = req.body?.type;
    let targetPath = "";
    let expectedType = "";
    let expectedVideo = null;

    if (type === "video") {
      const index = await readIndex(indexPath);
      const video = findVideo(index, req.body?.id);
      if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
      expectedVideo = video;
      targetPath = video.absolutePath;
      expectedType = "file";
    } else if (type === "folder") {
      const relativePath = typeof req.body?.relativePath === "string" ? req.body.relativePath : "";
      if (!relativePath) return res.status(400).json({ error: "Folder path is required." });
      if (relativePath === ".") return res.status(400).json({ error: "Cannot move the active library root to Trash." });
      targetPath = fromRelativePath(libraryRoot, relativePath);
      expectedType = "directory";
    } else {
      return res.status(400).json({ error: "Trash request type must be video or folder." });
    }

    if (!isInsideRoot(libraryRoot, targetPath)) {
      return res.status(400).json({ error: "Trash target is outside the active library root." });
    }
    return withPathReservations([{ path: targetPath, recursive: type === "folder" }], async () => {
      if (expectedVideo) {
        const refreshed = await revalidateReservedVideos(indexPath, [expectedVideo]);
        if (refreshed.missingIds.length) {
          return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
        }
        if (refreshed.changedVideo) {
          return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again." });
        }
      }
      const translationBusy = type === "folder"
        ? isBusyPath(targetPath, { recursive: true })
        : isBusyPath(targetPath);
      if (translationBusy) return rejectBusyTranslation(res);

      const stats = await readTrashTargetStats(targetPath);
      if (!stats) return res.status(409).json({ error: "Trash target changed or moved. Refresh the library and try again." });
      if (expectedType === "file" && !stats.isFile()) {
        return res.status(400).json({ error: "Trash target is not a video file." });
      }
      if (expectedType === "directory" && !stats.isDirectory()) {
        return res.status(400).json({ error: "Trash target is not a folder." });
      }
      if (expectedType === "directory") {
        try {
          await assertContainedDirectory(
            libraryRoot,
            targetPath,
            "Trash target changed or moved. Refresh the library and try again."
          );
        } catch (error) {
          return res.status(error?.code === "PATH_CONTAINMENT" ? 400 : 409).json({ error: error.message });
        }
      }

      const trashTargets = [targetPath];
      if (type === "video") {
        const subtitlePath = await findSubtitleCompanion(libraryRoot, targetPath);
        if (subtitlePath) trashTargets.push(subtitlePath);
      }

      try {
        for (const trashTarget of trashTargets) {
          await moveToTrash(trashTarget);
        }
      } catch (error) {
        return res.status(500).json({ error: error.message || "Move to Trash failed." });
      }
      if (expectedVideo) await recordDeletionHistory(recordDeletionState, [expectedVideo]);

      const index = await runScan("trash");
      return res.json({ ok: true, scan: index.scan });
    });
  };
}

export function createBatchTrashHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = null,
  recordDeletionState = userStatePath ? (videos) => recordDeletions(userStatePath, videos) : null,
  moveToTrash = movePathToTrash,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function batchTrashHandler(req, res) {
    const ids = normalizeVideoIds(req.body?.ids);
    if (!ids.length) return res.status(400).json({ error: "At least one video ID is required." });

    const index = await readIndex(indexPath);
    const { videos, missingIds } = findVideosByIds(index, ids);
    if (missingIds.length) {
      return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds });
    }

    for (const video of videos) {
      if (!isInsideRoot(libraryRoot, video.absolutePath)) {
        return res.status(400).json({ error: "Video path is outside the active library root.", id: video.id });
      }
    }
    return withPathReservations(
      videos.map((video) => ({ path: video.absolutePath, recursive: false })),
      async () => {
        const refreshed = await revalidateReservedVideos(indexPath, videos);
        if (refreshed.missingIds.length) {
          return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds: refreshed.missingIds });
        }
        if (refreshed.changedVideo) {
          return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: refreshed.changedVideo.id });
        }

        const trashTargets = [];
        for (const video of refreshed.videos) {
          if (isBusyPath(video.absolutePath)) return rejectBusyTranslation(res);
          const sourceStats = await readTrashTargetStats(video.absolutePath);
          if (!sourceStats) {
            return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: video.id });
          }
          if (!sourceStats.isFile()) {
            return res.status(400).json({ error: "Trash target is not a video file.", id: video.id });
          }
          trashTargets.push(video.absolutePath);
          const subtitlePath = await findSubtitleCompanion(libraryRoot, video.absolutePath);
          if (subtitlePath) trashTargets.push(subtitlePath);
        }

        try {
          for (const trashTarget of trashTargets) {
            await moveToTrash(trashTarget);
          }
        } catch (error) {
          return res.status(500).json({ error: error.message || "Batch move to Trash failed." });
        }
        await recordDeletionHistory(recordDeletionState, refreshed.videos);

        const nextIndex = await runScan("trash");
        return res.json({ ok: true, moved: refreshed.videos.map((video) => video.id), scan: nextIndex.scan });
      }
    );
  };
}

export function createMoveHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = USER_STATE_PATH,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function moveHandler(req, res) {
    if (req.body?.type !== "video") {
      return res.status(400).json({ error: "Move request type must be video." });
    }

    const index = await readIndex(indexPath);
    const video = findVideo(index, req.body?.id);
    if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
    if (!isInsideRoot(libraryRoot, video.absolutePath)) {
      return res.status(400).json({ error: "Video path is outside the active library root." });
    }
    const targetDir = normalizeTargetDir(req.body?.targetDir);
    const targetDirPath = fromRelativePath(libraryRoot, targetDir);
    if (!isInsideRoot(libraryRoot, targetDirPath)) {
      return res.status(400).json({ error: "Move destination is outside the active library root." });
    }

    return withPathReservations([{ path: video.absolutePath, recursive: false }], async () => {
      const refreshed = await revalidateReservedVideos(indexPath, [video]);
      if (refreshed.missingIds.length) {
        return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
      }
      if (refreshed.changedVideo) {
        return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again." });
      }
      const currentVideo = refreshed.videos[0];
      if (isBusyPath(currentVideo.absolutePath)) return rejectBusyTranslation(res);

      const sourceStats = await readTrashTargetStats(currentVideo.absolutePath);
      if (!sourceStats) return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again." });
      if (!sourceStats.isFile()) return res.status(400).json({ error: "Move target is not a video file." });

      try {
        await assertContainedDirectory(libraryRoot, targetDirPath, "Move destination folder does not exist.");
        const destinationPath = path.join(targetDirPath, currentVideo.fileName);
        await moveVideoFileAndCompanion({ libraryRoot, sourcePath: currentVideo.absolutePath, destinationPath });
        const destinationStats = await fs.promises.stat(destinationPath);
        const relativePath = toRelativePath(libraryRoot, destinationPath);
        await moveVideoState(userStatePath, currentVideo.id, stableVideoId(relativePath, destinationStats));
        const nextIndex = await runScan("move");
        return res.json({ ok: true, relativePath, scan: nextIndex.scan });
      } catch (error) {
        return res.status(error?.code === "PATH_CONTAINMENT" ? 400 : 500).json({ error: error.message || "Move failed." });
      }
    });
  };
}

export function createBatchMoveHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = USER_STATE_PATH,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function batchMoveHandler(req, res) {
    const ids = normalizeVideoIds(req.body?.ids);
    if (!ids.length) return res.status(400).json({ error: "At least one video ID is required." });

    const index = await readIndex(indexPath);
    const { videos, missingIds } = findVideosByIds(index, ids);
    if (missingIds.length) {
      return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds });
    }

    const targetDir = normalizeTargetDir(req.body?.targetDir);
    const targetDirPath = fromRelativePath(libraryRoot, targetDir);
    if (!isInsideRoot(libraryRoot, targetDirPath)) {
      return res.status(400).json({ error: "Move destination is outside the active library root." });
    }

    for (const video of videos) {
      if (!isInsideRoot(libraryRoot, video.absolutePath)) {
        return res.status(400).json({ error: "Video path is outside the active library root.", id: video.id });
      }
    }
    return withPathReservations(
      videos.map((video) => ({ path: video.absolutePath, recursive: false })),
      async () => {
        const refreshed = await revalidateReservedVideos(indexPath, videos);
        if (refreshed.missingIds.length) {
          return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds: refreshed.missingIds });
        }
        if (refreshed.changedVideo) {
          return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: refreshed.changedVideo.id });
        }
        try {
          await assertContainedDirectory(libraryRoot, targetDirPath, "Move destination folder does not exist.");
        } catch (error) {
          return res.status(400).json({ error: error.message || "Move destination folder is unavailable." });
        }

        const plans = [];
        const allOperations = [];
        for (const video of refreshed.videos) {
          if (isBusyPath(video.absolutePath)) return rejectBusyTranslation(res);
          const sourceStats = await readTrashTargetStats(video.absolutePath);
          if (!sourceStats) {
            return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: video.id });
          }
          if (!sourceStats.isFile()) {
            return res.status(400).json({ error: "Move target is not a video file.", id: video.id });
          }

          const destinationPath = path.join(targetDirPath, video.fileName);
          const operations = await buildVideoMoveOperations({ libraryRoot, sourcePath: video.absolutePath, destinationPath });
          plans.push({ video, destinationPath, operations });
          allOperations.push(...operations);
        }

        try {
          await assertMoveOperationsAvailable(libraryRoot, allOperations);
        } catch (error) {
          const status = /already exists/i.test(error.message) ? 409 : 400;
          return res.status(status).json({ error: error.message || "Move preflight failed." });
        }

        try {
          for (const plan of plans) await runMoveOperations(libraryRoot, plan.operations);
        } catch (error) {
          return res.status(error?.code === "PATH_CONTAINMENT" ? 400 : 500).json({ error: error.message || "Batch move failed." });
        }

        const moved = [];
        for (const plan of plans) {
          const destinationStats = await fs.promises.stat(plan.destinationPath);
          const relativePath = toRelativePath(libraryRoot, plan.destinationPath);
          await moveVideoState(userStatePath, plan.video.id, stableVideoId(relativePath, destinationStats));
          moved.push({ id: plan.video.id, relativePath });
        }

        const nextIndex = await runScan("move");
        return res.json({ ok: true, moved, scan: nextIndex.scan });
      }
    );
  };
}

export function createBatchCreateFolderHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = USER_STATE_PATH,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function batchCreateFolderHandler(req, res) {
    const ids = normalizeVideoIds(req.body?.ids);
    if (!ids.length) return res.status(400).json({ error: "At least one video ID is required." });

    const folderName = normalizeFolderName(req.body?.folderName);
    if (!folderName) return res.status(400).json({ error: "Folder name must not contain folder separators." });

    const parentDir = normalizeTargetDir(req.body?.parentDir);
    const parentDirPath = fromRelativePath(libraryRoot, parentDir);
    const targetDirPath = path.join(parentDirPath, folderName);
    if (!isInsideRoot(libraryRoot, parentDirPath) || !isInsideRoot(libraryRoot, targetDirPath)) {
      return res.status(400).json({ error: "Folder target is outside the active library root." });
    }

    const index = await readIndex(indexPath);
    const { videos, missingIds } = findVideosByIds(index, ids);
    if (missingIds.length) {
      return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds });
    }

    for (const video of videos) {
      if (!isInsideRoot(libraryRoot, video.absolutePath)) {
        return res.status(400).json({ error: "Video path is outside the active library root.", id: video.id });
      }
    }
    return withPathReservations(
      videos.map((video) => ({ path: video.absolutePath, recursive: false })),
      async () => {
        const refreshed = await revalidateReservedVideos(indexPath, videos);
        if (refreshed.missingIds.length) {
          return res.status(404).json({ error: "Some videos were not found. Refresh the library and try again.", missingIds: refreshed.missingIds });
        }
        if (refreshed.changedVideo) {
          return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: refreshed.changedVideo.id });
        }
        try {
          await assertContainedDirectory(libraryRoot, parentDirPath, "Parent folder does not exist.");
        } catch (error) {
          return res.status(400).json({ error: error.message || "Parent folder is unavailable." });
        }
        const existingTarget = await readTrashTargetStats(targetDirPath);
        if (existingTarget) return res.status(409).json({ error: `Folder already exists: ${folderName}` });

        const plans = [];
        const allOperations = [];
        for (const video of refreshed.videos) {
          if (isBusyPath(video.absolutePath)) return rejectBusyTranslation(res);
          const sourceStats = await readTrashTargetStats(video.absolutePath);
          if (!sourceStats) {
            return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again.", id: video.id });
          }
          if (!sourceStats.isFile()) {
            return res.status(400).json({ error: "Move target is not a video file.", id: video.id });
          }

          const destinationPath = path.join(targetDirPath, video.fileName);
          const operations = await buildVideoMoveOperations({ libraryRoot, sourcePath: video.absolutePath, destinationPath });
          plans.push({ video, destinationPath, operations });
          allOperations.push(...operations);
        }

        try {
          await assertMoveOperationsAvailable(libraryRoot, allOperations);
        } catch (error) {
          const status = /already exists/i.test(error.message) ? 409 : 400;
          return res.status(status).json({ error: error.message || "Move preflight failed." });
        }

        try {
          await fs.promises.mkdir(targetDirPath);
          await assertContainedDirectory(libraryRoot, targetDirPath, "Created folder is unavailable.");
          for (const plan of plans) await runMoveOperations(libraryRoot, plan.operations);
        } catch (error) {
          return res.status(error?.code === "PATH_CONTAINMENT" ? 400 : 500).json({ error: error.message || "Create folder failed." });
        }

        const moved = [];
        for (const plan of plans) {
          const destinationStats = await fs.promises.stat(plan.destinationPath);
          const relativePath = toRelativePath(libraryRoot, plan.destinationPath);
          await moveVideoState(userStatePath, plan.video.id, stableVideoId(relativePath, destinationStats));
          moved.push({ id: plan.video.id, relativePath });
        }

        const nextIndex = await runScan("create-folder");
        return res.json({
          ok: true,
          relativePath: toRelativePath(libraryRoot, targetDirPath),
          moved,
          scan: nextIndex.scan
        });
      }
    );
  };
}

export function createRenameHandler({
  libraryRoot,
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = USER_STATE_PATH,
  runScan = () => scanLibrary({ libraryRoot, indexPath, thumbnailDir }),
  isBusyPath = () => false,
  withPathReservations = (_reservations, operation) => operation()
}) {
  return async function renameHandler(req, res) {
    const type = req.body?.type;

    if (type === "video") {
      const index = await readIndex(indexPath);
      const video = findVideo(index, req.body?.id);
      if (!video) return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
      if (!isInsideRoot(libraryRoot, video.absolutePath)) {
        return res.status(400).json({ error: "Video path is outside the active library root." });
      }
      const newName = normalizeVideoFileName(req.body?.newName, video.fileName);
      if (!newName) return res.status(400).json({ error: "New video name must be a supported file name without folder separators." });
      const destinationPath = path.join(path.dirname(video.absolutePath), newName);

      return withPathReservations([{ path: video.absolutePath, recursive: false }], async () => {
        const refreshed = await revalidateReservedVideos(indexPath, [video]);
        if (refreshed.missingIds.length) {
          return res.status(404).json({ error: "Video not found. Refresh the library and try again." });
        }
        if (refreshed.changedVideo) {
          return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again." });
        }
        const currentVideo = refreshed.videos[0];
        if (isBusyPath(currentVideo.absolutePath)) return rejectBusyTranslation(res);
        const sourceStats = await readTrashTargetStats(currentVideo.absolutePath);
        if (!sourceStats) return res.status(409).json({ error: "Video changed or moved. Refresh the library and try again." });
        if (!sourceStats.isFile()) return res.status(400).json({ error: "Rename target is not a video file." });

        try {
          await moveVideoFileAndCompanion({ libraryRoot, sourcePath: currentVideo.absolutePath, destinationPath });
          const destinationStats = await fs.promises.stat(destinationPath);
          const relativePath = toRelativePath(libraryRoot, destinationPath);
          await moveVideoState(userStatePath, currentVideo.id, stableVideoId(relativePath, destinationStats));
          const nextIndex = await runScan("rename");
          return res.json({ ok: true, relativePath, scan: nextIndex.scan });
        } catch (error) {
          return res.status(500).json({ error: error.message || "Rename failed." });
        }
      });
    }

    if (type === "folder") {
      const relativePath = typeof req.body?.relativePath === "string" ? req.body.relativePath : "";
      if (!relativePath) return res.status(400).json({ error: "Folder path is required." });
      if (relativePath === ".") return res.status(400).json({ error: "Cannot rename the active library root." });
      const newName = normalizeFolderName(req.body?.newName);
      if (!newName) return res.status(400).json({ error: "New folder name must not contain folder separators." });

      const sourcePath = fromRelativePath(libraryRoot, relativePath);
      const destinationPath = path.join(path.dirname(sourcePath), newName);
      if (!isInsideRoot(libraryRoot, sourcePath) || !isInsideRoot(libraryRoot, destinationPath)) {
        return res.status(400).json({ error: "Rename target is outside the active library root." });
      }
      return withPathReservations([{ path: sourcePath, recursive: true }], async () => {
        if (isBusyPath(sourcePath, { recursive: true })) return rejectBusyTranslation(res);
        try {
          await assertContainedDirectory(
            libraryRoot,
            sourcePath,
            "Rename target folder changed or moved. Refresh the library and try again."
          );
          await assertContainedDirectory(
            libraryRoot,
            path.dirname(destinationPath),
            "Rename target parent folder changed or moved. Refresh the library and try again."
          );
          await assertDestinationAvailable(destinationPath);
          await fs.promises.rename(sourcePath, destinationPath);
          const nextIndex = await runScan("rename");
          return res.json({ ok: true, relativePath: toRelativePath(libraryRoot, destinationPath), scan: nextIndex.scan });
        } catch (error) {
          return res.status(error?.code === "PATH_CONTAINMENT" ? 400 : 500).json({ error: error.message || "Rename failed." });
        }
      });
    }

    return res.status(400).json({ error: "Rename request type must be video or folder." });
  };
}

export function createApp({
  libraryRoot = resolveLibraryRoot(),
  indexPath = INDEX_PATH,
  thumbnailDir = THUMBNAIL_DIR,
  userStatePath = USER_STATE_PATH,
  distDir = path.resolve("dist"),
  playerCommand = resolvePlayerCommand(),
  translatorCommand,
  translatorRunner,
  translationWorkspaceRoot,
  getAudioOutput = detectAudioOutput,
  launchNonce = "",
  startWatcher = true,
  createWatcher = createLibraryWatcher,
  scanEventBroker = createScanEventBroker(),
  createTranslationManagerFn = createTranslationManager,
  resourceCloseTimeoutMs = DEFAULT_BROWSER_RESOURCE_CLOSE_TIMEOUT_MS
} = {}) {
  const app = express();
  app.use(requireLoopbackRequest);
  app.use(express.json());
  app.use("/thumbs", express.static(thumbnailDir, { fallthrough: true }));

  const translationManager = createTranslationManagerFn({
    translatorCommand,
    translatorRunner,
    translationWorkspaceRoot,
    eventBroker: scanEventBroker
  });
  const translationStartup = Promise.resolve()
    .then(() => translationManager.start());
  void translationStartup.catch((error) => {
    scanEventBroker.publish("translation:error", { message: error.message || String(error) });
  });
  app.locals.translationStartup = translationStartup;
  const requireTranslationReady = (handler) => async (req, res, next) => {
    try {
      await translationStartup;
    } catch (error) {
      return res.status(503).json({
        error: `Translation service is unavailable: ${error.message || String(error)}`
      });
    }
    return handler(req, res, next);
  };
  const pathOperationCoordinator = createPathOperationCoordinator();
  const withPathReservations = (reservations, operation) => (
    pathOperationCoordinator.run(reservations, operation)
  );
  const activeEventResponses = new Set();

  let activeScan = null;
  async function runScan(reason = "manual") {
    if (activeScan) return activeScan;
    scanEventBroker.publish("scan:start", { reason });
    activeScan = scanLibrary({ libraryRoot, indexPath, thumbnailDir }).then((index) => {
      scanEventBroker.publish("scan:complete", {
        reason,
        generatedAt: index.generatedAt,
        scan: index.scan
      });
      return index;
    }).catch((error) => {
      scanEventBroker.publish("scan:error", { reason, message: error.message });
      throw error;
    }).finally(() => {
      activeScan = null;
    });
    return activeScan;
  }

  const watcher = startWatcher
    ? createWatcher({
        libraryRoot,
        onChange: () => runScan("watch").catch(() => null)
      })
    : null;
  if (watcher) watcher.start();

  let closeResourcesPromise = null;
  app.locals.closeResources = () => {
    if (closeResourcesPromise) return closeResourcesPromise;
    closeResourcesPromise = (async () => {
      const responseFailures = [];
      for (const response of activeEventResponses) {
        try {
          response.end();
        } catch (error) {
          responseFailures.push(error);
        }
      }
      activeEventResponses.clear();

      const cleanup = Promise.allSettled([
        translationStartup.catch(() => {}),
        Promise.resolve().then(() => watcher?.stop()),
        Promise.resolve().then(() => translationManager.close())
      ]);
      const results = await promiseWithDeadline(
        cleanup,
        resourceCloseTimeoutMs,
        `Browser resource cleanup timed out after ${resourceCloseTimeoutMs} ms.`
      );
      const failures = [
        ...responseFailures,
        ...results
          .filter((result) => result.status === "rejected")
          .map((result) => result.reason)
      ];
      if (failures.length) throw new AggregateError(failures, "Failed to close Browser resources.");
    })();
    return closeResourcesPromise;
  };

  app.get("/api/health", (_req, res) => {
    res.json({ ok: true, launchNonce });
  });
  app.get("/api/audio-output", async (_req, res) => {
    res.set("Cache-Control", "no-store");
    res.json(await getAudioOutput());
  });
  app.get(
    "/api/state",
    requireTranslationReady(createStateHandler({
      libraryRoot,
      indexPath,
      thumbnailDir,
      userStatePath,
      getActiveScan: () => activeScan,
      runScan,
      decorateVideos: (videos) => translationManager.decorateVideos(videos),
      getWatcherStatus: () => watcher?.getStatus() || { enabled: false, running: false, error: null }
    }))
  );
  app.get("/api/events", createEventsHandler({ broker: scanEventBroker, activeResponses: activeEventResponses }));
  app.post("/api/scan", async (_req, res, next) => {
    try {
      const index = activeScan ? await activeScan : await runScan("manual");
      res.json({ ok: true, scan: index.scan });
    } catch (error) {
      next(error);
    }
  });
  app.post("/api/favorite", createFavoriteHandler({ indexPath, userStatePath }));
  app.post("/api/keep", createKeepHandler({ indexPath, userStatePath }));
  app.post("/api/play", createPlayHandler({ libraryRoot, indexPath, userStatePath, playerCommand, getAudioOutput }));
  app.post("/api/batch/translate", requireTranslationReady(createBatchTranslateHandler({
    indexPath,
    libraryRoot,
    submitPaths: (paths, options) => translationManager.submitPaths(paths, options),
    withPathReservations
  })));
  const isBusyPath = (inputPath, options) => translationManager.isBusyPath(inputPath, options);
  app.post("/api/trash", requireTranslationReady(createTrashHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));
  app.post("/api/move", requireTranslationReady(createMoveHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));
  app.post("/api/batch/trash", requireTranslationReady(createBatchTrashHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));
  app.post("/api/batch/move", requireTranslationReady(createBatchMoveHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));
  app.post("/api/batch/create-folder", requireTranslationReady(createBatchCreateFolderHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));
  app.post("/api/rename", requireTranslationReady(createRenameHandler({ libraryRoot, indexPath, thumbnailDir, userStatePath, runScan, isBusyPath, withPathReservations })));

  if (fs.existsSync(distDir)) {
    app.use(express.static(distDir));
    app.get(/.*/, (_req, res) => res.sendFile(path.join(distDir, "index.html")));
  }

  app.use((error, _req, res, _next) => {
    res.status(500).json({ error: error.message });
  });

  return app;
}
