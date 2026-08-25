#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

for required_tool in go node npm cmake c++ tar; do
    command -v "${required_tool}" >/dev/null 2>&1 ||
        workflow_fail "missing build tool ${required_tool}; run make bootstrap"
done

[[ -d "${REPO_ROOT}/apps/web/node_modules" ]] ||
    workflow_fail 'apps/web/node_modules is missing; run make bootstrap'

prepare_build_dir
mkdir -p "${BUILD_DIR}/bin" "${BUILD_DIR}/cache/go-build" \
    "${BUILD_DIR}/cache/go-path" "${BUILD_DIR}/translator-runner"

(
    cd "${REPO_ROOT}"
    export GOCACHE="${BUILD_DIR}/cache/go-build"
    export GOPATH="${BUILD_DIR}/cache/go-path"
    run_logged go build -o "${BUILD_DIR}/bin/mytube" ./cmd/mytube
)

(
    cd "${REPO_ROOT}/components/player"
    export GOCACHE="${BUILD_DIR}/cache/go-build"
    export GOPATH="${BUILD_DIR}/cache/go-path"
    run_logged go build -o "${BUILD_DIR}/bin/pp" ./cmd/pp
)

run_logged cmake -S "${REPO_ROOT}/components/translator" \
    -B "${BUILD_DIR}/translator" -DCMAKE_BUILD_TYPE=Release
run_logged cmake --build "${BUILD_DIR}/translator" -j "${JOBS}"

install -m 0755 "${REPO_ROOT}/components/translator/scripts/run.sh" \
    "${BUILD_DIR}/translator-runner/run.sh"
install -m 0644 "${REPO_ROOT}/components/translator/scripts/lib-terminal-ui.sh" \
    "${BUILD_DIR}/translator-runner/lib-terminal-ui.sh"
install -m 0644 "${REPO_ROOT}/components/translator/scripts/lib-endpoint-broker.sh" \
    "${BUILD_DIR}/translator-runner/lib-endpoint-broker.sh"

(
    cd "${REPO_ROOT}/apps/web"
    run_logged npm run build -- --outDir "${BUILD_DIR}/web" --emptyOutDir
)

"${WORKFLOW_DIR}/package-browser-runtime.sh"

[[ -x "${BUILD_DIR}/bin/mytube" ]] || workflow_fail 'MyTube CLI build did not create mytube'
[[ -x "${BUILD_DIR}/bin/pp" ]] || workflow_fail 'Player build did not create pp'
[[ -x "${BUILD_DIR}/translator/video-translator" ]] ||
    workflow_fail 'Translator build did not create video-translator'
[[ -x "${BUILD_DIR}/translator-runner/run.sh" ]] ||
    workflow_fail 'Translator runner bundle is missing run.sh'
[[ -f "${BUILD_DIR}/translator-runner/lib-terminal-ui.sh" ]] ||
    workflow_fail 'Translator runner bundle is missing lib-terminal-ui.sh'
[[ -f "${BUILD_DIR}/translator-runner/lib-endpoint-broker.sh" ]] ||
    workflow_fail 'Translator runner bundle is missing lib-endpoint-broker.sh'
[[ -f "${BUILD_DIR}/web/index.html" ]] || workflow_fail 'Browser build did not create index.html'
[[ -f "${BUILD_DIR}/browser-runtime/src/server/server.mjs" ]] ||
    workflow_fail 'Browser runtime is missing server.mjs'
[[ -f "${BUILD_DIR}/browser-runtime/LICENSE" ]] ||
    workflow_fail 'Browser runtime is missing LICENSE'
[[ -d "${BUILD_DIR}/browser-runtime/node_modules/express" ]] ||
    workflow_fail 'Browser runtime is missing Express'
[[ ! -d "${BUILD_DIR}/browser-runtime/node_modules/vite" ]] ||
    workflow_fail 'Browser runtime contains Vite'
