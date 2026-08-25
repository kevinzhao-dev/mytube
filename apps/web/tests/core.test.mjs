import test from "node:test";
import assert from "node:assert/strict";
import os from "node:os";
import path from "node:path";
import { resolveLibraryRoot, resolvePlayerCommand, resolveRuntimeConfig } from "../src/server/config.mjs";
import { isInsideRoot, toRelativePath } from "../src/server/paths.mjs";
import { shouldExcludeForSafety } from "../src/server/safety.mjs";
import { formatBytes } from "../src/server/format.mjs";

test("resolveLibraryRoot prefers env over file config and default", () => {
  const root = resolveLibraryRoot({
    env: { VIDEO_BROWSER_ROOT: "/Volumes/Media/Videos" },
    fileConfig: { libraryRoot: "/tmp/other" },
    defaultRoot: "/tmp/default"
  });
  assert.equal(root, path.resolve("/Volumes/Media/Videos"));
});

test("resolveLibraryRoot expands a leading tilde from environment", () => {
  const root = resolveLibraryRoot({
    env: { VIDEO_BROWSER_ROOT: "~/Downloads" },
    fileConfig: { libraryRoot: "/tmp/other" },
    defaultRoot: "/tmp/default"
  });
  assert.equal(root, path.join(os.homedir(), "Downloads"));
});

test("resolveLibraryRoot expands a standalone tilde", () => {
  const root = resolveLibraryRoot({
    env: {},
    fileConfig: { libraryRoot: "~" },
    defaultRoot: "/tmp/default"
  });
  assert.equal(root, os.homedir());
});

test("resolvePlayerCommand prefers env override", () => {
  const command = resolvePlayerCommand({
    env: { VIDEO_BROWSER_PLAYER: "/custom/pp" },
    homeDir: "/Users/example",
    exists: () => true
  });
  assert.equal(command, path.resolve("/custom/pp"));
});

test("resolvePlayerCommand prefers user-local pp over PATH command", () => {
  const command = resolvePlayerCommand({
    env: {},
    homeDir: "/Users/example",
    exists: (candidate) => candidate === "/Users/example/.local/bin/pp"
  });
  assert.equal(command, "/Users/example/.local/bin/pp");
});

test("resolveRuntimeConfig uses every explicit installed-runtime path", () => {
  const cwd = path.resolve("/tmp/browser repo");
  const config = resolveRuntimeConfig({
    cwd,
    env: {
      VIDEO_BROWSER_ROOT: "/Volumes/Media/Videos",
      VIDEO_BROWSER_INDEX_PATH: "/Volumes/Media/Videos/.mytube/index.json",
      VIDEO_BROWSER_USER_STATE_PATH: "/Volumes/Media/Videos/.mytube/user-state.json",
      VIDEO_BROWSER_THUMBNAIL_DIR: "/Volumes/Media/Videos/.mytube/thumbnails",
      VIDEO_BROWSER_DIST_DIR: "/opt/mytube/web",
      VIDEO_BROWSER_PLAYER: "/opt/mytube/bin/pp",
      VIDEO_BROWSER_TRANSLATOR: "/opt/mytube/libexec/video-translator",
      VIDEO_BROWSER_TRANSLATOR_RUNNER: "/opt/mytube/libexec/translator/run.sh",
      VIDEO_TRANSLATOR_WORKSPACE_ROOT: "/Volumes/Work/translate-output",
      VIDEO_BROWSER_HOST: "127.0.0.1",
      VIDEO_BROWSER_PORT: "5174",
      VIDEO_BROWSER_LISTEN_FD: "3",
      VIDEO_BROWSER_LAUNCH_NONCE: "launch-nonce"
    },
    fileConfig: {},
    homeDir: "/Users/example",
    exists: () => false
  });

  assert.deepEqual(config, {
    libraryRoot: path.resolve("/Volumes/Media/Videos"),
    indexPath: path.resolve("/Volumes/Media/Videos/.mytube/index.json"),
    userStatePath: path.resolve("/Volumes/Media/Videos/.mytube/user-state.json"),
    thumbnailDir: path.resolve("/Volumes/Media/Videos/.mytube/thumbnails"),
    distDir: path.resolve("/opt/mytube/web"),
    playerCommand: path.resolve("/opt/mytube/bin/pp"),
    translatorCommand: path.resolve("/opt/mytube/libexec/video-translator"),
    translatorRunner: path.resolve("/opt/mytube/libexec/translator/run.sh"),
    translationWorkspaceRoot: path.resolve("/Volumes/Work/translate-output"),
    host: "127.0.0.1",
    port: 5174,
    listenFd: 3,
    launchNonce: "launch-nonce"
  });
});

test("resolveRuntimeConfig keeps repository development defaults", () => {
  const cwd = path.resolve("/tmp/browser repo");
  const config = resolveRuntimeConfig({
    cwd,
    env: {},
    fileConfig: { libraryRoot: "~/Movies" },
    homeDir: "/Users/example",
    exists: () => false
  });

  assert.equal(config.libraryRoot, path.resolve("/Users/example/Movies"));
  assert.equal(config.indexPath, path.join(cwd, "data/index.json"));
  assert.equal(config.userStatePath, path.join(cwd, "data/user-state.json"));
  assert.equal(config.thumbnailDir, path.join(cwd, ".cache/thumbnails"));
  assert.equal(config.distDir, path.join(cwd, "dist"));
  assert.equal(config.playerCommand, "pp");
  assert.equal(
    config.translatorCommand,
    path.resolve(cwd, "../../components/translator/build/video-translator")
  );
  assert.equal(
    config.translatorRunner,
    path.resolve(cwd, "../../components/translator/scripts/run.sh")
  );
  assert.equal(config.translationWorkspaceRoot, "/Users/example/translate-output");
  assert.equal(config.host, "127.0.0.1");
  assert.equal(config.port, 5174);
  assert.equal(config.listenFd, null);
  assert.equal(config.launchNonce, "");
});

test("resolveRuntimeConfig rejects an invalid inherited listener descriptor", () => {
  assert.throws(
    () => resolveRuntimeConfig({
      env: { VIDEO_BROWSER_LISTEN_FD: "not-a-fd" },
      fileConfig: {}
    }),
    /VIDEO_BROWSER_LISTEN_FD/
  );
});

test("resolveRuntimeConfig rejects a non-loopback Browser host", () => {
  assert.throws(
    () => resolveRuntimeConfig({
      env: { VIDEO_BROWSER_HOST: "0.0.0.0" },
      fileConfig: {}
    }),
    /loopback/
  );
});

test("isInsideRoot accepts descendants and rejects siblings", () => {
  const root = path.resolve("/tmp/library");
  assert.equal(isInsideRoot(root, path.join(root, "movie.mp4")), true);
  assert.equal(isInsideRoot(root, path.resolve("/tmp/library-other/movie.mp4")), false);
});

test("toRelativePath returns slash-separated relative paths", () => {
  const root = path.resolve("/tmp/library");
  assert.equal(toRelativePath(root, path.join(root, "A", "clip.mp4")), "A/clip.mp4");
});

test("safety filter allows explicit adult ages and excludes underage labels", () => {
  assert.equal(shouldExcludeForSafety("folder/example 18歲 clip.mp4"), false);
  assert.equal(shouldExcludeForSafety("folder/example 19歲 clip.mp4"), false);
  assert.equal(shouldExcludeForSafety("folder/example 17歲 clip.mp4"), true);
  assert.equal(shouldExcludeForSafety("folder/example 10代 clip.mp4"), true);
  assert.equal(shouldExcludeForSafety("folder/ordinary travel movie.mp4"), false);
});

test("formatBytes renders compact binary units", () => {
  assert.equal(formatBytes(1024), "1.0 KB");
  assert.equal(formatBytes(1024 * 1024), "1.0 MB");
  assert.equal(formatBytes(1024 * 1024 * 3), "3.0 MB");
});
