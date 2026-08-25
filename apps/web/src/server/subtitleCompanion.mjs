import fs from "node:fs/promises";
import path from "node:path";

export function subtitleCompanionPath(videoPath) {
  const extension = path.extname(videoPath);
  return `${extension ? videoPath.slice(0, -extension.length) : videoPath}.srt`;
}

export async function readTranslationFileState(videoPath, { stat = fs.stat } = {}) {
  const subtitlePath = subtitleCompanionPath(videoPath);
  let hasSubtitle = false;
  try {
    hasSubtitle = (await stat(subtitlePath)).isFile();
  } catch (error) {
    if (error?.code !== "ENOENT") throw error;
  }
  return {
    translationEligible: path.extname(videoPath).toLowerCase() === ".mp4",
    hasSubtitle,
    subtitlePath
  };
}
