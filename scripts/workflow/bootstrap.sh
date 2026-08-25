#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

print_missing_dependencies() {
    local missing formula
    printf 'Missing or incompatible dependencies:\n' >&2
    for missing in "${MISSING_TOOLS[@]}"; do
        printf '  - %s\n' "${missing}" >&2
    done
    for missing in "${MISSING_TOOLS[@]}"; do
        if [[ "${missing}" == 'C++ compiler' ]]; then
            printf 'Install Xcode Command Line Tools with: xcode-select --install\n' >&2
            break
        fi
    done
    if (( ${#MISSING_FORMULAE[@]} > 0 )); then
        printf 'Homebrew formulae:' >&2
        for formula in "${MISSING_FORMULAE[@]}"; do printf ' %s' "${formula}" >&2; done
        printf '\nRun: brew install' >&2
        for formula in "${MISSING_FORMULAE[@]}"; do printf ' %q' "${formula}" >&2; done
        printf '\n' >&2
    fi
}

collect_missing_dependencies
if (( ${#MISSING_TOOLS[@]} > 0 )); then
    print_missing_dependencies

    if [[ -z "${INSTALL_SYSTEM_DEPS}" ]]; then
        if [[ "$(uname -s)" == Darwin ]] && ! command -v brew >/dev/null 2>&1; then
            printf 'Install Homebrew from https://brew.sh/\n' >&2
        fi
        exit 1
    fi

    [[ "$(uname -s)" == Darwin ]] ||
        workflow_fail 'automatic system dependency installation is supported only on macOS'
    (( ${#MISSING_FORMULAE[@]} > 0 )) ||
        workflow_fail 'missing dependencies require manual installation'
    brew_path="$(command -v brew 2>/dev/null || true)"
    [[ -n "${brew_path}" ]] || workflow_fail 'Homebrew is required; install it from https://brew.sh/'

    run_logged "${brew_path}" install "${MISSING_FORMULAE[@]}"
    collect_missing_dependencies
    if (( ${#MISSING_TOOLS[@]} > 0 )); then
        print_missing_dependencies
        workflow_fail 'dependencies remain missing after Homebrew installation'
    fi
fi

prepare_build_dir
(cd "${REPO_ROOT}/apps/web" && run_logged npm ci)
run_logged cmake -S "${REPO_ROOT}/components/translator" \
    -B "${BUILD_DIR}/translator" -DCMAKE_BUILD_TYPE=Release
