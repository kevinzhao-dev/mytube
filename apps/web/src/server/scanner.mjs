import crypto from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";
import { formatBytes } from "./format.mjs";
import { probeDuration, generateSnapshot } from "./mediaTools.mjs";
import { shouldExcludeForSafety } from "./safety.mjs";
import { toRelativePath } from "./paths.mjs";
import { writeIndex } from "./indexStore.mjs";
import { readTranslationFileState } from "./subtitleCompanion.mjs";

const VIDEO_EXTENSIONS = new Set([".mp4", ".mov", ".mkv", ".webm", ".avi", ".m4v", ".ts"]);
const SNAPSHOT_POINTS = [0.1, 0.35, 0.6, 0.85];

export function isSupportedVideo(filePath) {
  return VIDEO_EXTENSIONS.has(path.extname(filePath).toLowerCase());
}

export function stableVideoId(relativePath, stats) {
  return crypto
    .createHash("sha1")
    .update(`${relativePath}:${stats.size}:${Math.trunc(stats.mtimeMs)}`)
    .digest("hex");
}

async function walk(dir, root, results, counters) {
  const entries = await fs.readdir(dir, { withFileTypes: true });
  for (const entry of entries) {
    const absolutePath = path.join(dir, entry.name);
    const relativePath = toRelativePath(root, absolutePath);
    if (
      entry.name === "video-browser" ||
      entry.name === "node_modules" ||
      entry.name === ".cache" ||
      entry.name === "dist"
    ) {
      counters.skipped += 1;
      continue;
    }
    if (entry.name.startsWith(".") && entry.name !== ".") {
      counters.skipped += 1;
      continue;
    }
    if (entry.isDirectory()) {
      await walk(absolutePath, root, results, counters);
      continue;
    }
    if (!entry.isFile()) continue;
    if (entry.name.endsWith(".crdownload") || entry.name.endsWith(".part")) {
      counters.skipped += 1;
      continue;
    }
    if (!isSupportedVideo(entry.name)) {
      counters.skipped += 1;
      continue;
    }
    if (shouldExcludeForSafety(relativePath)) {
      counters.excluded += 1;
      continue;
    }
    results.push({ absolutePath, relativePath });
  }
}

function parentDirOf(relativePath) {
  const dir = path.posix.dirname(relativePath);
  return dir === "." ? "." : dir;
}

function buildFolders(videos) {
  const folders = new Map();
  for (const video of videos) {
    const parts = video.parentDir === "." ? [] : video.parentDir.split("/");
    for (let i = 0; i < parts.length; i += 1) {
      const folderPath = parts.slice(0, i + 1).join("/");
      const parentDir = i === 0 ? "." : parts.slice(0, i).join("/");
      if (!folders.has(folderPath)) {
        folders.set(folderPath, {
          relativePath: folderPath,
          displayName: parts[i],
          parentDir,
          childFolderCount: 0,
          childVideoCount: 0
        });
      }
    }
  }
  for (const folder of folders.values()) {
    folder.childFolderCount = [...folders.values()].filter((candidate) => candidate.parentDir === folder.relativePath).length;
    folder.childVideoCount = videos.filter((video) => video.parentDir === folder.relativePath).length;
  }
  return [...folders.values()];
}

async function fileExists(filePath) {
  try {
    await fs.access(filePath);
    return true;
  } catch {
    return false;
  }
}

export async function scanLibrary({
  libraryRoot,
  indexPath = path.resolve("data/index.json"),
  thumbnailDir = path.resolve(".cache/thumbnails"),
  mediaTools = { probeDuration, generateSnapshot }
}) {
  const counters = { accepted: 0, excluded: 0, skipped: 0, errors: [] };
  const candidates = [];
  await fs.mkdir(thumbnailDir, { recursive: true });
  await walk(libraryRoot, libraryRoot, candidates, counters);

  const videos = [];
  for (const candidate of candidates) {
    try {
      const stats = await fs.stat(candidate.absolutePath);
      const { translationEligible, hasSubtitle } = await readTranslationFileState(candidate.absolutePath);
      const id = stableVideoId(candidate.relativePath, stats);
      const duration = await mediaTools.probeDuration(candidate.absolutePath);
      const snapshots = [];
      for (let i = 0; i < SNAPSHOT_POINTS.length; i += 1) {
        const snapshotPath = path.join(thumbnailDir, `${id}-${i}.jpg`);
        const exists = await fileExists(snapshotPath);
        if (!exists && duration) {
          await mediaTools.generateSnapshot(candidate.absolutePath, snapshotPath, duration * SNAPSHOT_POINTS[i]);
        }
        snapshots.push(`/thumbs/${id}-${i}.jpg`);
      }
      videos.push({
        id,
        absolutePath: candidate.absolutePath,
        relativePath: candidate.relativePath,
        parentDir: parentDirOf(candidate.relativePath),
        fileName: path.posix.basename(candidate.relativePath),
        size: stats.size,
        sizeLabel: formatBytes(stats.size),
        modifiedTime: new Date(stats.mtimeMs).toISOString(),
        duration,
        translationEligible,
        hasSubtitle,
        snapshots
      });
      counters.accepted += 1;
    } catch (error) {
      counters.errors.push({ path: candidate.relativePath, message: error.message });
    }
  }

  const index = {
    libraryRoot,
    generatedAt: new Date().toISOString(),
    scan: { status: "ready", ...counters },
    videos,
    folders: buildFolders(videos)
  };
  await writeIndex(index, indexPath);
  return index;
}
