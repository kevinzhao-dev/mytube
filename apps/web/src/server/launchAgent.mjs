import path from "node:path";

function xmlEscape(value) {
  return String(value)
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll("\"", "&quot;")
    .replaceAll("'", "&apos;");
}

function renderStringEntry(key, value) {
  return `    <key>${xmlEscape(key)}</key>\n    <string>${xmlEscape(value)}</string>`;
}

export function buildLaunchAgentPlist({
  label = "com.mytube.video-browser",
  projectRoot,
  envPath = "/usr/bin/env",
  nodePath = "node",
  logDir = path.join(projectRoot, "logs"),
  environment = {}
}) {
  const envEntries = Object.entries(environment)
    .filter(([, value]) => value !== undefined && value !== "")
    .map(([key, value]) => renderStringEntry(key, value))
    .join("\n");

  return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key>
  <string>${xmlEscape(label)}</string>
  <key>ProgramArguments</key>
  <array>
    <string>${xmlEscape(envPath)}</string>
    <string>${xmlEscape(nodePath)}</string>
    <string>src/server/server.mjs</string>
  </array>
  <key>WorkingDirectory</key>
  <string>${xmlEscape(projectRoot)}</string>
  <key>EnvironmentVariables</key>
  <dict>
${envEntries}
  </dict>
  <key>RunAtLoad</key>
  <true/>
  <key>KeepAlive</key>
  <true/>
  <key>StandardOutPath</key>
  <string>${xmlEscape(path.join(logDir, "server.out.log"))}</string>
  <key>StandardErrorPath</key>
  <string>${xmlEscape(path.join(logDir, "server.err.log"))}</string>
</dict>
</plist>
`;
}
