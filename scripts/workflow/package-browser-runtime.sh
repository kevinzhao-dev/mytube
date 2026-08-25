#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

browser_source="${REPO_ROOT}/apps/web"
runtime_dir="${BUILD_DIR}/browser-runtime"
npm_cache="${BUILD_DIR}/cache/npm"
pack_dir=''
runtime_stage=''
previous_runtime=''

cleanup() {
    local status=$?
    trap - EXIT
    if [[ -n "${previous_runtime}" && -e "${previous_runtime}" && ! -e "${runtime_dir}" ]]; then
        mv "${previous_runtime}" "${runtime_dir}" || true
    fi
    rm -rf -- "${pack_dir}" "${runtime_stage}"
    exit "${status}"
}

[[ -d "${browser_source}/node_modules" ]] ||
    workflow_fail 'apps/web/node_modules is missing; run make bootstrap'

prepare_build_dir
require_owned_build_dir
mkdir -p "${npm_cache}"
pack_dir="$(mktemp -d "${BUILD_DIR}/.browser-pack.XXXXXX")"
runtime_stage="$(mktemp -d "${BUILD_DIR}/.browser-runtime.XXXXXX")"
trap cleanup EXIT

(
    cd "${browser_source}"
    npm_config_cache="${npm_cache}" npm pack --pack-destination "${pack_dir}"
)

shopt -s nullglob
archives=("${pack_dir}"/*.tgz)
shopt -u nullglob
[[ ${#archives[@]} -eq 1 ]] ||
    workflow_fail "Browser runtime pack must produce exactly one archive; found ${#archives[@]}"

tar -xzf "${archives[0]}" -C "${runtime_stage}" --strip-components=1
install -m 0644 "${REPO_ROOT}/LICENSE" "${runtime_stage}/LICENSE"
[[ -f "${runtime_stage}/package.json" ]] || workflow_fail 'packed Browser runtime is missing package.json'
[[ -f "${runtime_stage}/LICENSE" ]] || workflow_fail 'packed Browser runtime is missing LICENSE'
[[ -f "${runtime_stage}/src/server/server.mjs" ]] || workflow_fail 'packed Browser runtime is missing server.mjs'
[[ -d "${runtime_stage}/node_modules/express" ]] || workflow_fail 'packed Browser runtime is missing Express'
[[ ! -d "${runtime_stage}/node_modules/vite" ]] || workflow_fail 'packed Browser runtime contains Vite'

if [[ -e "${runtime_dir}" ]]; then
    previous_runtime="$(mktemp -d "${BUILD_DIR}/.browser-runtime.previous.XXXXXX")"
    rm -rf -- "${previous_runtime}"
    mv "${runtime_dir}" "${previous_runtime}"
fi
if ! mv "${runtime_stage}" "${runtime_dir}"; then
    workflow_fail 'failed to promote packed Browser runtime'
fi
runtime_stage=''
rm -rf -- "${previous_runtime}"
previous_runtime=''
