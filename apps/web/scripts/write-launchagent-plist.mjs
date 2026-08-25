import fs from "node:fs/promises";
import path from "node:path";
import { buildLaunchAgentPlist } from "../src/server/launchAgent.mjs";

const [plistPath, projectRoot, nodePath, label] = process.argv.slice(2);

if (!plistPath || !projectRoot || !nodePath || !label) {
  console.error("Usage: node scripts/write-launchagent-plist.mjs <plistPath> <projectRoot> <nodePath> <label>");
  process.exit(64);
}

const logDir = process.env.VIDEO_BROWSER_LOG_DIR ||
  (process.env.HOME
    ? path.join(process.env.HOME, "Library", "Logs", "video-browser")
    : path.join(projectRoot, "logs"));
const environment = {
  VIDEO_BROWSER_HOST: process.env.VIDEO_BROWSER_HOST || "127.0.0.1",
  VIDEO_BROWSER_PORT: process.env.VIDEO_BROWSER_PORT || "5174",
  PATH: process.env.PATH || "/usr/local/bin:/opt/homebrew/bin:/usr/bin:/bin"
};

if (process.env.VIDEO_BROWSER_ROOT) {
  environment.VIDEO_BROWSER_ROOT = process.env.VIDEO_BROWSER_ROOT;
}

const plist = buildLaunchAgentPlist({
  label,
  projectRoot,
  nodePath,
  logDir,
  environment
});

await fs.mkdir(path.dirname(plistPath), { recursive: true });
await fs.mkdir(logDir, { recursive: true });
await fs.writeFile(plistPath, plist, "utf8");
