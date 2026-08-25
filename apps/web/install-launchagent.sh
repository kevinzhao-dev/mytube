#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "$0")" && pwd)"
LABEL="${VIDEO_BROWSER_LAUNCH_LABEL:-com.mytube.video-browser}"
PLIST_PATH="${HOME}/Library/LaunchAgents/${LABEL}.plist"
NODE_BIN="${NODE_BIN:-$(command -v node)}"
GUI_TARGET="gui/$(id -u)"
LOG_DIR="${VIDEO_BROWSER_LOG_DIR:-${HOME}/Library/Logs/video-browser}"

if [[ -z "${NODE_BIN}" ]]; then
  echo "node must be available before installing the LaunchAgent." >&2
  exit 69
fi

"${NODE_BIN}" "${PROJECT_ROOT}/scripts/write-launchagent-plist.mjs" \
  "${PLIST_PATH}" \
  "${PROJECT_ROOT}" \
  "${NODE_BIN}" \
  "${LABEL}"

launchctl bootout "${GUI_TARGET}" "${PLIST_PATH}" >/dev/null 2>&1 || true
launchctl enable "${GUI_TARGET}/${LABEL}"
launchctl bootstrap "${GUI_TARGET}" "${PLIST_PATH}"
launchctl kickstart -k "${GUI_TARGET}/${LABEL}"

echo "Installed ${LABEL}"
echo "Plist: ${PLIST_PATH}"
echo "Logs: ${LOG_DIR}/server.out.log and ${LOG_DIR}/server.err.log"
