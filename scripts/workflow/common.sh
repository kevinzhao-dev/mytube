#!/usr/bin/env bash

workflow_fail() {
    printf 'mytube workflow: %s\n' "$*" >&2
    exit 1
}

WORKFLOW_DIR="$(cd -P "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEFAULT_REPO_ROOT="$(cd -P "${WORKFLOW_DIR}/../.." && pwd)"
requested_repo_root="${MYTUBE_REPO_ROOT:-${DEFAULT_REPO_ROOT}}"
[[ -d "${requested_repo_root}" ]] || workflow_fail "repository root does not exist: ${requested_repo_root}"
REPO_ROOT="$(cd -P "${requested_repo_root}" && pwd)"
BUILD_ROOT_MARKER='.mytube-build-root'
BUILD_ROOT_MARKER_VALUE='mytube-build-root-v1'

normalize_repo_path() {
    local normalized
    case "$1" in
        /*) normalized="$1" ;;
        *) normalized="${REPO_ROOT}/$1" ;;
    esac
    while [[ "${normalized}" != / && "${normalized}" == */ ]]; do
        normalized="${normalized%/}"
    done
    printf '%s\n' "${normalized}"
}

require_repo_root() {
    local marker
    for marker in \
        components/player/go.mod \
        components/translator/CMakeLists.txt \
        apps/web/package-lock.json; do
        [[ -f "${REPO_ROOT}/${marker}" ]] ||
            workflow_fail "repository root is missing ${marker}: ${REPO_ROOT}"
    done
}

require_repo_child() {
    local candidate="$1" parent physical_parent
    case "/${candidate}/" in
        */../*|*/./*) workflow_fail "path traversal is not allowed: ${candidate}" ;;
    esac
    [[ "${candidate}" != "${REPO_ROOT}" ]] ||
        workflow_fail "path must stay below repository root: ${candidate}"
    parent="$(dirname "${candidate}")"
    [[ -d "${parent}" ]] || workflow_fail "path parent must already exist: ${candidate}"
    physical_parent="$(cd -P "${parent}" && pwd)"
    [[ "${physical_parent}" == "${REPO_ROOT}" || "${physical_parent}" == "${REPO_ROOT}/"* ]] ||
        workflow_fail "path must stay below repository root: ${candidate}"
}

validate_build_dir_path() {
    local candidate="$1" physical_candidate physical_parent protected resolved_candidate
    require_repo_child "${candidate}"
    [[ ! -L "${candidate}" ]] || workflow_fail "BUILD_DIR must not be a symlink: ${candidate}"
    physical_parent="$(cd -P "$(dirname "${candidate}")" && pwd)"
    physical_candidate="${physical_parent}/$(basename "${candidate}")"
    resolved_candidate="${physical_candidate}"
    if [[ -e "${candidate}" ]]; then
        [[ -d "${candidate}" ]] || workflow_fail "BUILD_DIR must be a directory: ${candidate}"
        resolved_candidate="$(cd -P "${candidate}" && pwd)"
    fi
    [[ "${resolved_candidate}" == "${REPO_ROOT}/"* ]] ||
        workflow_fail "BUILD_DIR must stay below repository root: ${candidate}"
    for protected in \
        "${REPO_ROOT}/.git" \
        "${REPO_ROOT}/.worktrees" \
        "${REPO_ROOT}/apps" \
        "${REPO_ROOT}/components" \
        "${REPO_ROOT}/docs" \
        "${REPO_ROOT}/scripts" \
        "${REPO_ROOT}/tests" \
        "${REPO_ROOT}/.gitignore" \
        "${REPO_ROOT}/Makefile" \
        "${REPO_ROOT}/README.md"; do
        if [[ "${resolved_candidate}" == "${protected}" ||
            "${resolved_candidate}" == "${protected}/"* ||
            "${protected}" == "${resolved_candidate}/"* ]]; then
            workflow_fail "BUILD_DIR overlaps repository-owned source: ${candidate}"
        fi
    done
}

require_owned_build_dir() {
    local marker_value
    [[ -e "${BUILD_DIR}" || -L "${BUILD_DIR}" ]] || return 0
    [[ -d "${BUILD_DIR}" && ! -L "${BUILD_DIR}" ]] ||
        workflow_fail "BUILD_DIR path is not an owned directory: ${BUILD_DIR}"
    [[ -f "${BUILD_DIR}/${BUILD_ROOT_MARKER}" ]] ||
        workflow_fail "BUILD_DIR path is not owned by MyTube: ${BUILD_DIR}"
    marker_value="$(cat "${BUILD_DIR}/${BUILD_ROOT_MARKER}")"
    [[ "${marker_value}" == "${BUILD_ROOT_MARKER_VALUE}" ]] ||
        workflow_fail "BUILD_DIR ownership marker is invalid: ${BUILD_DIR}"
}

prepare_build_dir() {
    local entries=() marker_tmp
    validate_build_dir_path "${BUILD_DIR}"
    if [[ -e "${BUILD_DIR}" || -L "${BUILD_DIR}" ]]; then
        [[ -d "${BUILD_DIR}" && ! -L "${BUILD_DIR}" ]] ||
            workflow_fail "BUILD_DIR must be a directory: ${BUILD_DIR}"
        if [[ -f "${BUILD_DIR}/${BUILD_ROOT_MARKER}" ]]; then
            require_owned_build_dir
            return 0
        fi
        shopt -s nullglob dotglob
        entries=("${BUILD_DIR}"/*)
        shopt -u nullglob dotglob
        (( ${#entries[@]} == 0 )) ||
            workflow_fail "BUILD_DIR is not owned by MyTube and is not empty: ${BUILD_DIR}"
    else
        mkdir -p "${BUILD_DIR}"
    fi
    marker_tmp="${BUILD_DIR}/${BUILD_ROOT_MARKER}.tmp.$$"
    printf '%s\n' "${BUILD_ROOT_MARKER_VALUE}" >"${marker_tmp}"
    mv "${marker_tmp}" "${BUILD_DIR}/${BUILD_ROOT_MARKER}"
}

detect_jobs() {
    local detected=''
    if command -v sysctl >/dev/null 2>&1; then
        detected="$(sysctl -n hw.ncpu 2>/dev/null || true)"
    fi
    if [[ ! "${detected}" =~ ^[1-9][0-9]*$ ]] && command -v getconf >/dev/null 2>&1; then
        detected="$(getconf _NPROCESSORS_ONLN 2>/dev/null || true)"
    fi
    [[ "${detected}" =~ ^[1-9][0-9]*$ ]] || detected=1
    printf '%s\n' "${detected}"
}

numeric_version() {
    local value="$1"
    value="${value#v}"
    value="${value#go}"
    printf '%s\n' "${value}"
}

version_at_least() {
    local actual required
    local actual_major actual_minor actual_patch
    local required_major required_minor required_patch
    actual="$(numeric_version "$1")"
    required="$(numeric_version "$2")"
    IFS=. read -r actual_major actual_minor actual_patch _ <<<"${actual}"
    IFS=. read -r required_major required_minor required_patch _ <<<"${required}"
    actual_minor="${actual_minor:-0}"
    actual_patch="${actual_patch:-0}"
    required_minor="${required_minor:-0}"
    required_patch="${required_patch:-0}"
    actual_patch="${actual_patch%%[^0-9]*}"
    required_patch="${required_patch%%[^0-9]*}"
    [[ "${actual_major}" =~ ^[0-9]+$ && "${actual_minor}" =~ ^[0-9]+$ && "${actual_patch}" =~ ^[0-9]+$ ]] || return 1
    [[ "${required_major}" =~ ^[0-9]+$ && "${required_minor}" =~ ^[0-9]+$ && "${required_patch}" =~ ^[0-9]+$ ]] || return 1
    (( 10#${actual_major} > 10#${required_major} )) && return 0
    (( 10#${actual_major} < 10#${required_major} )) && return 1
    (( 10#${actual_minor} > 10#${required_minor} )) && return 0
    (( 10#${actual_minor} < 10#${required_minor} )) && return 1
    (( 10#${actual_patch} >= 10#${required_patch} ))
}

node_version_supported() {
    local version major minor patch
    version="$(numeric_version "$1")"
    IFS=. read -r major minor patch _ <<<"${version}"
    minor="${minor:-0}"
    patch="${patch:-0}"
    patch="${patch%%[^0-9]*}"
    [[ "${major}" =~ ^[0-9]+$ && "${minor}" =~ ^[0-9]+$ && "${patch}" =~ ^[0-9]+$ ]] || return 1
    if (( 10#${major} == 20 )); then
        version_at_least "${version}" 20.19.0
    elif (( 10#${major} == 22 )); then
        version_at_least "${version}" 22.12.0
    else
        (( 10#${major} > 22 ))
    fi
}

run_logged() {
    printf '+ ' >&2
    printf '%q ' "$@" >&2
    printf '\n' >&2
    "$@"
}

MISSING_TOOLS=()
MISSING_FORMULAE=()

add_missing() {
    local tool="$1" formula="${2:-}" existing
    MISSING_TOOLS+=("${tool}")
    [[ -n "${formula}" ]] || return 0
    for existing in "${MISSING_FORMULAE[@]:-}"; do
        [[ "${existing}" == "${formula}" ]] && return 0
    done
    MISSING_FORMULAE+=("${formula}")
}

command_path() {
    command -v "$1" 2>/dev/null || true
}

sqlite3_development_available() {
    local compiler="$1" probe_dir probe_source probe_binary status=0
    probe_dir="$(mktemp -d "${TMPDIR:-/tmp}/mytube-sqlite-probe.XXXXXX")"
    probe_source="${probe_dir}/probe.cpp"
    probe_binary="${probe_dir}/probe"
    printf '%s\n' '#include <sqlite3.h>' \
        'int main() { return sqlite3_libversion() == nullptr; }' >"${probe_source}"
    "${compiler}" -std=c++17 "${probe_source}" -lsqlite3 -o "${probe_binary}" \
        >/dev/null 2>&1 || status=$?
    rm -rf -- "${probe_dir}"
    return "${status}"
}

collect_missing_dependencies() {
    local path output version compiler=''
    MISSING_TOOLS=()
    MISSING_FORMULAE=()

    path="$(command_path go)"
    if [[ -z "${path}" ]]; then
        add_missing 'Go 1.22+' go
    else
        output="$("${path}" version 2>/dev/null || true)"
        version="${output#* go}"
        version="${version%% *}"
        version="${version#go}"
        version_at_least "${version}" 1.22.0 || add_missing "Go 1.22+ (found ${version:-unknown})" go
    fi

    path="$(command_path node)"
    if [[ -z "${path}" ]]; then
        add_missing 'Node.js 20.19+ or 22.12+' node
    else
        output="$("${path}" --version 2>/dev/null || true)"
        node_version_supported "${output}" || add_missing "Node.js ${output:-unknown}" node
    fi

    [[ -n "$(command_path npm)" ]] || add_missing npm node

    path="$(command_path cmake)"
    if [[ -z "${path}" ]]; then
        add_missing 'CMake 3.20+' cmake
    else
        output="$("${path}" --version 2>/dev/null || true)"
        version="${output#*version }"
        version="${version%%[[:space:]]*}"
        version_at_least "${version}" 3.20.0 || add_missing "CMake 3.20+ (found ${version:-unknown})" cmake
    fi

    path="$(command_path ctest)"
    if [[ -z "${path}" ]]; then
        add_missing 'CTest 3.20+' cmake
    else
        output="$("${path}" --version 2>/dev/null || true)"
        version="${output#*version }"
        version="${version%%[[:space:]]*}"
        version_at_least "${version}" 3.20.0 || add_missing "CTest 3.20+ (found ${version:-unknown})" cmake
    fi

    compiler="$(command_path "${CXX:-c++}")"
    if [[ -z "${compiler}" ]]; then
        add_missing 'C++ compiler' ''
    elif ! sqlite3_development_available "${compiler}"; then
        add_missing 'SQLite3 development files' sqlite
    fi

    [[ -n "$(command_path mpv)" ]] || add_missing mpv mpv
    [[ -n "$(command_path ffmpeg)" ]] || add_missing ffmpeg ffmpeg
    [[ -n "$(command_path ffprobe)" ]] || add_missing ffprobe ffmpeg
    [[ -n "$(command_path whisper-cli)" ]] || add_missing whisper-cli whisper-cpp
    [[ -n "$(command_path llama-server)" ]] || add_missing llama-server llama.cpp
}

require_repo_root

BUILD_DIR="$(normalize_repo_path "${BUILD_DIR:-.build}")"
validate_build_dir_path "${BUILD_DIR}"
PREFIX="${PREFIX:-${HOME}/.local}"
BINDIR="${BINDIR:-${PREFIX}/bin}"
LIBEXECDIR="${LIBEXECDIR:-${PREFIX}/libexec/mytube}"
DATADIR="${DATADIR:-${PREFIX}/share/mytube}"
JOBS="${JOBS:-$(detect_jobs)}"
INSTALL_SYSTEM_DEPS="${INSTALL_SYSTEM_DEPS:-}"

[[ "${JOBS}" =~ ^[1-9][0-9]*$ ]] || workflow_fail "JOBS must be a positive integer: ${JOBS}"
[[ -z "${INSTALL_SYSTEM_DEPS}" || "${INSTALL_SYSTEM_DEPS}" == 1 ]] ||
    workflow_fail "INSTALL_SYSTEM_DEPS must be unset or 1"

export REPO_ROOT BUILD_DIR PREFIX BINDIR LIBEXECDIR DATADIR JOBS INSTALL_SYSTEM_DEPS
