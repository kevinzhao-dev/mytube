import { spawn } from "node:child_process";

const children = [
  spawn(process.execPath, ["src/server/server.mjs"], { stdio: ["ignore", "inherit", "inherit"] }),
  spawn("npx", ["vite", "--host", "127.0.0.1"], { stdio: ["ignore", "inherit", "inherit"] })
];

for (const child of children) {
  child.on("exit", (code) => {
    if (code && code !== 0) process.exitCode = code;
    for (const other of children) {
      if (other !== child && !other.killed) other.kill("SIGTERM");
    }
  });
}

process.on("SIGINT", () => {
  for (const child of children) child.kill("SIGINT");
});
