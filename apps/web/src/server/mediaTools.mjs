import { spawn } from "node:child_process";

function run(command, args) {
  return new Promise((resolve) => {
    const child = spawn(command, args, { stdio: ["ignore", "pipe", "pipe"] });
    let stdout = "";
    let stderr = "";
    child.stdout.on("data", (chunk) => {
      stdout += chunk;
    });
    child.stderr.on("data", (chunk) => {
      stderr += chunk;
    });
    child.on("error", (error) => resolve({ ok: false, stdout, stderr: error.message }));
    child.on("close", (code) => resolve({ ok: code === 0, stdout, stderr }));
  });
}

export async function probeDuration(videoPath) {
  const result = await run("ffprobe", [
    "-v",
    "error",
    "-show_entries",
    "format=duration",
    "-of",
    "default=noprint_wrappers=1:nokey=1",
    videoPath
  ]);
  if (!result.ok) return null;
  const duration = Number.parseFloat(result.stdout.trim());
  return Number.isFinite(duration) && duration > 0 ? duration : null;
}

export async function generateSnapshot(videoPath, outputPath, seconds) {
  const result = await run("ffmpeg", [
    "-y",
    "-ss",
    String(Math.max(0, seconds)),
    "-i",
    videoPath,
    "-frames:v",
    "1",
    "-vf",
    "scale=360:-1",
    "-q:v",
    "4",
    outputPath
  ]);
  return result.ok;
}
