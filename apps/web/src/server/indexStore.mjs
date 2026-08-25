import fs from "node:fs/promises";
import path from "node:path";

export const EMPTY_INDEX = {
  libraryRoot: "",
  generatedAt: null,
  scan: { status: "idle", accepted: 0, excluded: 0, skipped: 0, errors: [] },
  videos: [],
  folders: []
};

export async function readIndex(indexPath = path.resolve("data/index.json")) {
  try {
    return JSON.parse(await fs.readFile(indexPath, "utf8"));
  } catch (error) {
    if (error.code === "ENOENT") return EMPTY_INDEX;
    throw error;
  }
}

export async function writeIndex(index, indexPath = path.resolve("data/index.json")) {
  await fs.mkdir(path.dirname(indexPath), { recursive: true });
  const tempPath = `${indexPath}.tmp`;
  await fs.writeFile(tempPath, JSON.stringify(index, null, 2));
  await fs.rename(tempPath, indexPath);
}

function buildFolderLatestModifiedTimes(videos = []) {
  const latestByFolder = new Map();
  for (const video of videos) {
    if (!video.modifiedTime) continue;
    const parts = video.parentDir === "." ? [] : video.parentDir.split("/");
    for (let index = 0; index < parts.length; index += 1) {
      const folderPath = parts.slice(0, index + 1).join("/");
      const current = latestByFolder.get(folderPath);
      if (!current || Date.parse(video.modifiedTime) > Date.parse(current)) {
        latestByFolder.set(folderPath, video.modifiedTime);
      }
    }
  }
  return latestByFolder;
}

function isInFolder(video, currentDir) {
  if (currentDir === ".") return true;
  return video.parentDir === currentDir || video.parentDir.startsWith(`${currentDir}/`);
}

export function buildFolderView(index, currentDir = ".", { recursive = false } = {}) {
  const normalizedDir = currentDir === "" ? "." : currentDir;
  const latestByFolder = buildFolderLatestModifiedTimes(index.videos);
  return {
    libraryRoot: index.libraryRoot,
    currentDir: normalizedDir,
    recursive: Boolean(recursive),
    scan: index.scan,
    folders: recursive ? [] : index.folders
      .filter((folder) => folder.parentDir === normalizedDir)
      .map((folder) => ({
        ...folder,
        latestModifiedTime: latestByFolder.get(folder.relativePath) || null
      }))
      .sort((a, b) => a.displayName.localeCompare(b.displayName)),
    videos: index.videos
      .filter((video) => recursive ? isInFolder(video, normalizedDir) : video.parentDir === normalizedDir)
      .sort((a, b) => a.fileName.localeCompare(b.fileName))
  };
}

export function findVideo(index, id) {
  return index.videos.find((video) => video.id === id) || null;
}
