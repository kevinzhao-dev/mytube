import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { assertLoopbackHost } from "./loopbackSecurity.mjs";

export const DEFAULT_LIBRARY_ROOT = "~/Downloads";

export function readLocalConfig(configPath = path.resolve("config/local.json")) {
  if (!fs.existsSync(configPath)) return {};
  return JSON.parse(fs.readFileSync(configPath, "utf8"));
}

export function resolveLibraryRoot({
  env = process.env,
  fileConfig = readLocalConfig(),
  defaultRoot = DEFAULT_LIBRARY_ROOT,
  cwd = process.cwd(),
  homeDir = os.homedir()
} = {}) {
  const configured = env.VIDEO_BROWSER_ROOT || fileConfig.libraryRoot || defaultRoot;
  const expanded = configured === "~"
    ? homeDir
    : configured.startsWith("~/")
      ? path.join(homeDir, configured.slice(2))
      : configured;
  return path.resolve(cwd, expanded);
}

export function resolvePlayerCommand({
  env = process.env,
  homeDir = process.env.HOME,
  exists = fs.existsSync,
  cwd = process.cwd()
} = {}) {
  if (env.VIDEO_BROWSER_PLAYER) return path.resolve(cwd, env.VIDEO_BROWSER_PLAYER);
  const localPlayer = path.join(homeDir || "", ".local/bin/pp");
  if (homeDir && exists(localPlayer)) return localPlayer;
  return "pp";
}

function resolveRuntimePath(value, fallback, cwd) {
  return path.resolve(cwd, value || fallback);
}

function resolveListenFd(value) {
  if (value === undefined || value === "") return null;
  const descriptor = Number(value);
  if (!Number.isInteger(descriptor) || descriptor < 0) {
    throw new Error("VIDEO_BROWSER_LISTEN_FD must be a non-negative integer.");
  }
  return descriptor;
}

export function resolveRuntimeConfig({
  env = process.env,
  cwd = process.cwd(),
  fileConfig = readLocalConfig(path.join(cwd, "config/local.json")),
  homeDir = os.homedir(),
  exists = fs.existsSync
} = {}) {
  const host = assertLoopbackHost(env.VIDEO_BROWSER_HOST || "127.0.0.1", "VIDEO_BROWSER_HOST");
  return {
    libraryRoot: resolveLibraryRoot({ env, fileConfig, cwd, homeDir }),
    indexPath: resolveRuntimePath(env.VIDEO_BROWSER_INDEX_PATH, "data/index.json", cwd),
    userStatePath: resolveRuntimePath(env.VIDEO_BROWSER_USER_STATE_PATH, "data/user-state.json", cwd),
    thumbnailDir: resolveRuntimePath(env.VIDEO_BROWSER_THUMBNAIL_DIR, ".cache/thumbnails", cwd),
    distDir: resolveRuntimePath(env.VIDEO_BROWSER_DIST_DIR, "dist", cwd),
    playerCommand: resolvePlayerCommand({ env, homeDir, exists, cwd }),
    translatorCommand: resolveRuntimePath(
      env.VIDEO_BROWSER_TRANSLATOR,
      "../../components/translator/build/video-translator",
      cwd
    ),
    translatorRunner: resolveRuntimePath(
      env.VIDEO_BROWSER_TRANSLATOR_RUNNER,
      "../../components/translator/scripts/run.sh",
      cwd
    ),
    translationWorkspaceRoot: resolveRuntimePath(
      env.VIDEO_TRANSLATOR_WORKSPACE_ROOT,
      path.join(homeDir, "translate-output"),
      cwd
    ),
    host,
    port: Number(env.VIDEO_BROWSER_PORT || 5174),
    listenFd: resolveListenFd(env.VIDEO_BROWSER_LISTEN_FD),
    launchNonce: env.VIDEO_BROWSER_LAUNCH_NONCE || ""
  };
}
