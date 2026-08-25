import { spawn } from "node:child_process";

export function shellQuote(value) {
  return `'${String(value).replace(/'/g, "'\\''")}'`;
}

export function buildPlayerArgs({ mute = true, latest = false, recursive = false } = {}) {
  return [
    ...(mute ? ["--mute"] : []),
    ...(latest ? ["--latest"] : []),
    ...(recursive ? ["-r"] : [])
  ];
}

export function buildPlayerCommand(command, videoPath, options = {}) {
  const args = buildPlayerArgs(options).join(" ");
  return `exec ${shellQuote(command)}${args ? ` ${args}` : ""} ${shellQuote(videoPath)}`;
}

export function buildTerminalAppleScript(command, videoPath, options = {}) {
  const shellCommand = buildPlayerCommand(command, videoPath, options)
    .replace(/\\/g, "\\\\")
    .replace(/"/g, '\\"');
  return `tell application "Terminal" to do script "${shellCommand}"`;
}

function waitForLauncher(child) {
  return new Promise((resolve, reject) => {
    let stderr = "";
    child.stderr?.on("data", (chunk) => {
      stderr += chunk.toString();
    });
    child.once("error", reject);
    child.once("exit", (code, signal) => {
      if (code === 0) {
        resolve();
        return;
      }
      const reason = stderr.trim() || `launcher exited with ${signal || `code ${code}`}`;
      reject(new Error(reason));
    });
  });
}

function launchWithTerminal(videoPath, command, spawnFn = spawn, options = {}) {
  const child = spawnFn("osascript", ["-e", buildTerminalAppleScript(command, videoPath, options)], {
    stdio: ["ignore", "ignore", "pipe"]
  });
  return waitForLauncher(child);
}

function launchDirect(videoPath, command, spawnFn = spawn, options = {}) {
  const child = spawnFn(command, [...buildPlayerArgs(options), videoPath], {
    detached: true,
    stdio: "ignore"
  });
  child.unref();
  return child;
}

function isTerminalAutomationDenied(error) {
  const message = error?.message || "";
  return message.includes("(-1743)") || /not authorized to send apple events/i.test(message);
}

export function launchPlayer(videoPath, command = "pp", platform = process.platform, spawnFn = spawn, options = {}) {
  if (platform === "darwin") {
    return launchWithTerminal(videoPath, command, spawnFn, options).catch((error) => {
      if (!isTerminalAutomationDenied(error)) throw error;
      launchDirect(videoPath, command, spawnFn, options);
    });
  }
  return launchDirect(videoPath, command, spawnFn, options);
}
