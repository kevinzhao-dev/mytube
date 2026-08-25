#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

clean_targets=(
    "${BUILD_DIR}"
    "${REPO_ROOT}/components/player/bin"
    "${REPO_ROOT}/components/player/.gocache"
    "${REPO_ROOT}/components/player/.gopath"
    "${REPO_ROOT}/components/translator/build"
    "${REPO_ROOT}/apps/web/dist"
)

for target in "${clean_targets[@]}"; do
    require_repo_child "${target}"
done
require_owned_build_dir

for target in "${clean_targets[@]}"; do
    if [[ -e "${target}" || -L "${target}" ]]; then
        rm -rf -- "${target}"
        printf 'Removed %s\n' "${target}"
    fi
done
