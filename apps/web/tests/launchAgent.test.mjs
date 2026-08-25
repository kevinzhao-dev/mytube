import test from "node:test";
import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { promisify } from "node:util";
import { buildLaunchAgentPlist } from "../src/server/launchAgent.mjs";

const execFileAsync = promisify(execFile);

test("buildLaunchAgentPlist uses the community service label by default", () => {
  const plist = buildLaunchAgentPlist({
    projectRoot: "/Users/example/MyTube"
  });

  assert.match(plist, /<key>Label<\/key>\s*<string>com\.mytube\.video-browser<\/string>/);
});

test("buildLaunchAgentPlist renders a user LaunchAgent for env-mediated node startup", () => {
  const plist = buildLaunchAgentPlist({
    label: "com.example.video-browser",
    projectRoot: "/Users/example/Video Browser & Tools",
    nodePath: "/opt/homebrew/bin/node",
    logDir: "/Users/example/Video Browser & Tools/logs",
    environment: {
      VIDEO_BROWSER_HOST: "127.0.0.1",
      VIDEO_BROWSER_PORT: "5174",
      VIDEO_BROWSER_ROOT: "/Users/example/Downloads"
    }
  });

  assert.match(plist, /<key>Label<\/key>\s*<string>com\.example\.video-browser<\/string>/);
  assert.match(plist, /<key>WorkingDirectory<\/key>\s*<string>\/Users\/example\/Video Browser &amp; Tools<\/string>/);
  assert.match(plist, /<string>\/usr\/bin\/env<\/string>\s*<string>\/opt\/homebrew\/bin\/node<\/string>\s*<string>src\/server\/server\.mjs<\/string>/);
  assert.match(plist, /<key>RunAtLoad<\/key>\s*<true\/>/);
  assert.match(plist, /<key>KeepAlive<\/key>\s*<true\/>/);
  assert.match(plist, /<key>StandardOutPath<\/key>\s*<string>\/Users\/example\/Video Browser &amp; Tools\/logs\/server\.out\.log<\/string>/);
  assert.match(plist, /<key>VIDEO_BROWSER_ROOT<\/key>\s*<string>\/Users\/example\/Downloads<\/string>/);
});

test("write-launchagent-plist stores launchd logs under the user's Library logs by default", async () => {
  const tmpDir = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-launch-"));
  const homeDir = path.join(tmpDir, "home");
  const projectRoot = path.join(tmpDir, "project");
  const plistPath = path.join(tmpDir, "com.example.video-browser.plist");
  await fs.mkdir(homeDir, { recursive: true });
  await fs.mkdir(projectRoot, { recursive: true });

  await execFileAsync(process.execPath, [
    path.resolve("scripts/write-launchagent-plist.mjs"),
    plistPath,
    projectRoot,
    "/opt/homebrew/bin/node",
    "com.example.video-browser"
  ], {
    env: {
      ...process.env,
      HOME: homeDir,
      PATH: "/opt/homebrew/bin:/usr/bin:/bin",
      VIDEO_BROWSER_HOST: "127.0.0.1",
      VIDEO_BROWSER_PORT: "5174"
    }
  });

  const plist = await fs.readFile(plistPath, "utf8");
  assert.match(
    plist,
    new RegExp(`<key>StandardOutPath</key>\\s*<string>${path.join(homeDir, "Library", "Logs", "video-browser", "server.out.log")}</string>`)
  );
});

test("install-launchagent re-enables a disabled label before bootstrapping", async () => {
  const tmpDir = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-install-"));
  const homeDir = path.join(tmpDir, "home");
  const binDir = path.join(tmpDir, "bin");
  const launchctlLog = path.join(tmpDir, "launchctl.log");
  await fs.mkdir(homeDir, { recursive: true });
  await fs.mkdir(binDir, { recursive: true });
  const launchctlPath = path.join(binDir, "launchctl");
  await fs.writeFile(launchctlPath, `#!/bin/sh\nprintf '%s\\n' "$*" >> "$LAUNCHCTL_LOG"\n`, "utf8");
  await fs.chmod(launchctlPath, 0o755);

  await execFileAsync("bash", [path.resolve("install-launchagent.sh")], {
    env: {
      ...process.env,
      HOME: homeDir,
      PATH: `${binDir}:/usr/bin:/bin`,
      NODE_BIN: process.execPath,
      VIDEO_BROWSER_LAUNCH_LABEL: "com.example.video-browser",
      LAUNCHCTL_LOG: launchctlLog
    }
  });

  const calls = (await fs.readFile(launchctlLog, "utf8")).trim().split("\n");
  const enableIndex = calls.findIndex((call) => call === `enable gui/${process.getuid()}/com.example.video-browser`);
  assert.ok(enableIndex > calls.findIndex((call) => call.startsWith("bootout ")));
  assert.ok(enableIndex < calls.findIndex((call) => call.startsWith("bootstrap ")));
});

test("install-launchagent uses the community service label by default", async () => {
  const tmpDir = await fs.mkdtemp(path.join(os.tmpdir(), "video-browser-install-label-"));
  const homeDir = path.join(tmpDir, "home");
  const binDir = path.join(tmpDir, "bin");
  const launchctlLog = path.join(tmpDir, "launchctl.log");
  await fs.mkdir(homeDir, { recursive: true });
  await fs.mkdir(binDir, { recursive: true });
  const launchctlPath = path.join(binDir, "launchctl");
  await fs.writeFile(launchctlPath, `#!/bin/sh\nprintf '%s\\n' "$*" >> "$LAUNCHCTL_LOG"\n`, "utf8");
  await fs.chmod(launchctlPath, 0o755);

  await execFileAsync("bash", [path.resolve("install-launchagent.sh")], {
    env: {
      ...process.env,
      HOME: homeDir,
      PATH: `${binDir}:/usr/bin:/bin`,
      NODE_BIN: process.execPath,
      VIDEO_BROWSER_LAUNCH_LABEL: "",
      LAUNCHCTL_LOG: launchctlLog
    }
  });

  const plistPath = path.join(
    homeDir,
    "Library",
    "LaunchAgents",
    "com.mytube.video-browser.plist"
  );
  const plist = await fs.readFile(plistPath, "utf8");
  const calls = (await fs.readFile(launchctlLog, "utf8")).trim().split("\n");
  assert.match(plist, /<key>Label<\/key>\s*<string>com\.mytube\.video-browser<\/string>/);
  assert.ok(calls.includes(`enable gui/${process.getuid()}/com.mytube.video-browser`));
});
