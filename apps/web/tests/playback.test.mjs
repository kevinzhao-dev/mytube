import test from "node:test";
import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { PassThrough } from "node:stream";
import { buildPlayerCommand, buildTerminalAppleScript, launchPlayer, shellQuote } from "../src/server/playback.mjs";

function fakeLauncher({ code = 0, stderr = "" } = {}) {
  const child = new EventEmitter();
  child.stderr = new PassThrough();
  process.nextTick(() => {
    if (stderr) child.stderr.write(stderr);
    child.stderr.end();
    child.emit("exit", code, null);
  });
  return child;
}

test("shellQuote safely quotes paths with spaces and apostrophes", () => {
  assert.equal(shellQuote("/tmp/A B/it's.mp4"), "'/tmp/A B/it'\\''s.mp4'");
});

test("buildTerminalAppleScript runs pp through Terminal with a TTY", () => {
  const script = buildTerminalAppleScript("/Users/me/.local/bin/pp", "/tmp/A B/movie.mp4");
  assert.match(script, /tell application "Terminal"/);
  assert.ok(script.includes("do script \"exec '/Users/me/.local/bin/pp' --mute '/tmp/A B/movie.mp4'\""));
});

test("buildPlayerCommand includes mute, latest, and recursive flags when requested", () => {
  assert.equal(
    buildPlayerCommand("pp", "/tmp/movie.mp4", { mute: true, latest: true, recursive: true }),
    "exec 'pp' --mute --latest -r '/tmp/movie.mp4'"
  );
});

test("buildPlayerCommand omits mute and recursive when disabled", () => {
  assert.equal(
    buildPlayerCommand("pp", "/tmp/movie.mp4", { mute: false, latest: true, recursive: false }),
    "exec 'pp' --latest '/tmp/movie.mp4'"
  );
});

test("launchPlayer uses osascript on macOS and waits for launcher success", async () => {
  let captured;
  await launchPlayer("/tmp/movie.mp4", "/Users/me/.local/bin/pp", "darwin", (command, args, options) => {
    captured = { command, args, options };
    return fakeLauncher();
  });

  assert.equal(captured.command, "osascript");
  assert.equal(captured.args[0], "-e");
  assert.deepEqual(captured.options.stdio, ["ignore", "ignore", "pipe"]);
});

test("launchPlayer passes selected flags to direct launchers", () => {
  let captured;
  const child = launchPlayer("/tmp/movie.mp4", "pp", "linux", (command, args, options) => {
    captured = { command, args, options };
    return { unref() {} };
  }, { mute: false, latest: true, recursive: true });

  assert.ok(child);
  assert.equal(captured.command, "pp");
  assert.deepEqual(captured.args, ["--latest", "-r", "/tmp/movie.mp4"]);
  assert.equal(captured.options.detached, true);
});

test("launchPlayer reports osascript errors on macOS", async () => {
  await assert.rejects(
    () => launchPlayer("/tmp/movie.mp4", "/Users/me/.local/bin/pp", "darwin", () => fakeLauncher({
      code: 1,
      stderr: "automation denied\n"
    })),
    /automation denied/
  );
});

test("launchPlayer falls back to direct launch when Terminal automation is denied", async () => {
  const calls = [];
  const result = await launchPlayer("/tmp/movie.mp4", "pp", "darwin", (command, args, options) => {
    const call = { command, args, options, unrefCalled: false };
    calls.push(call);
    if (command === "osascript") {
      return fakeLauncher({
        code: 1,
        stderr: "31:148: execution error: Not authorized to send Apple events to Terminal. (-1743)\n"
      });
    }
    return {
      unref() {
        call.unrefCalled = true;
      }
    };
  }, { mute: false, latest: true, recursive: true });

  assert.equal(result, undefined);
  assert.deepEqual(calls.map((call) => call.command), ["osascript", "pp"]);
  assert.deepEqual(calls[1].args, ["--latest", "-r", "/tmp/movie.mp4"]);
  assert.equal(calls[1].options.detached, true);
  assert.equal(calls[1].unrefCalled, true);
});
