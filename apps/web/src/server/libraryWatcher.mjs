import fs from "node:fs";
import path from "node:path";

const IGNORED_SEGMENTS = new Set([".cache", ".mytube", "data", "dist", "node_modules", "video-browser"]);

function normalizeRelativePath(relativePath) {
  if (!relativePath) return "";
  return String(relativePath).replaceAll(path.sep, "/");
}

export function shouldIgnoreWatchEvent(relativePath, {
  libraryRoot,
  projectRoot = process.cwd()
} = {}) {
  const normalizedPath = normalizeRelativePath(relativePath);
  if (!normalizedPath) return false;

  if (libraryRoot && projectRoot) {
    const projectRelative = normalizeRelativePath(path.relative(libraryRoot, projectRoot));
    if (projectRelative && !projectRelative.startsWith("..")) {
      if (normalizedPath === projectRelative || normalizedPath.startsWith(`${projectRelative}/`)) {
        return true;
      }
    }
  }

  return normalizedPath.split("/").some((segment) => IGNORED_SEGMENTS.has(segment));
}

export function createLibraryWatcher({
  libraryRoot,
  projectRoot = process.cwd(),
  onChange,
  debounceMs = 800,
  watch = fs.watch,
  setTimer = setTimeout,
  clearTimer = clearTimeout,
  recursive = process.platform === "darwin"
}) {
  let watcher = null;
  let timer = null;
  let lastEvent = null;
  const status = {
    enabled: false,
    running: false,
    recursive,
    debounceMs,
    pending: false,
    lastEventAt: null,
    lastEventPath: null,
    error: null
  };

  async function flush() {
    timer = null;
    status.pending = false;
    if (!lastEvent) return;
    const event = lastEvent;
    lastEvent = null;
    try {
      await onChange(event);
    } catch (error) {
      status.error = error.message || "Watch-triggered scan failed.";
    }
  }

  function schedule(eventType, filename) {
    const relativePath = normalizeRelativePath(filename);
    if (shouldIgnoreWatchEvent(relativePath, { libraryRoot, projectRoot })) return;

    status.pending = true;
    status.lastEventAt = new Date().toISOString();
    status.lastEventPath = relativePath;
    lastEvent = { eventType, relativePath };

    if (timer) clearTimer(timer);
    timer = setTimer(flush, debounceMs);
  }

  function recordWatchError(error) {
    status.enabled = false;
    status.running = false;
    status.pending = false;
    status.error = error.message || "Filesystem watching is unavailable.";
  }

  return {
    start() {
      if (watcher) return this.getStatus();
      try {
        watcher = watch(libraryRoot, { recursive }, schedule);
        if (typeof watcher.on === "function") {
          watcher.on("error", recordWatchError);
        }
        status.enabled = true;
        status.running = true;
        status.error = null;
      } catch (error) {
        status.enabled = false;
        status.running = false;
        status.error = error.message || "Filesystem watching is unavailable.";
      }
      return this.getStatus();
    },
    stop() {
      if (timer) {
        clearTimer(timer);
        timer = null;
      }
      if (watcher) {
        watcher.close();
        watcher = null;
      }
      status.pending = false;
      status.running = false;
      return this.getStatus();
    },
    getStatus() {
      return { ...status };
    }
  };
}
