#!/usr/bin/env bash
set -euo pipefail

WORKFLOW_TEST_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${WORKFLOW_TEST_DIR}/../.." && pwd)"

without_workflow_env() {
    env -u BUILD_DIR -u PREFIX -u BINDIR -u LIBEXECDIR -u DATADIR -u JOBS \
        -u INSTALL_SYSTEM_DEPS -u CXX -u MAKEFLAGS -u MFLAGS -u MAKELEVEL \
        -u MYTUBE_REPO_ROOT -u MYTUBE_WORKFLOW_TEST_COMMAND -u MYTUBE_COMPONENT_TEST_COMMAND \
        -u FAKE_TOOL_LOG -u FAKE_GO_VERSION -u FAKE_NODE_VERSION -u FAKE_CMAKE_VERSION \
        -u FAKE_CTEST_VERSION -u FAKE_SQLITE_PROBE_FAIL -u FAKE_UNAME \
        -u INSTALL_SYSTEM_DEPS_VALUE -u FAKE_NODE_VERSION_VALUE \
        -u FAKE_SQLITE_PROBE_FAIL_VALUE -u FAKE_UNAME_VALUE \
        -u INSTALL_TEST_PATH -u WORKFLOW_LOG -u FAKE_ORDER_LOG -u POLLUTION_PATH \
        -u FAKE_NPM_PACK_COUNT -u FAKE_NPM_PACK_MISSING_ENTRYPOINT "$@"
}

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

assert_file() { [[ -f "$1" ]] || fail "missing file: $1"; }
assert_dir() { [[ -d "$1" ]] || fail "missing directory: $1"; }
assert_absent() { [[ ! -e "$1" ]] || fail "unexpected path: $1"; }
assert_executable() { [[ -x "$1" ]] || fail "not executable: $1"; }

assert_file_content() {
    local file="$1" expected="$2"
    assert_file "${file}"
    assert_equals "${expected}" "$(cat "${file}")" "content of ${file}"
}

file_mode() {
    stat -f '%Lp' "$1" 2>/dev/null || stat -c '%a' "$1"
}

assert_contains() {
    local file="$1" expected="$2"
    grep -F -- "${expected}" "${file}" >/dev/null ||
        fail "${file} does not contain: ${expected}"
}

assert_equals() {
    local expected="$1" actual="$2" context="${3:-value}"
    [[ "${actual}" == "${expected}" ]] ||
        fail "${context}: expected [${expected}], got [${actual}]"
}

make_test_root() {
    local root
    root="$(mktemp -d "${TMPDIR:-/tmp}/mytube-workflow-test.XXXXXX")"
    (cd -P "${root}" && pwd)
}

make_fixture_repo() {
    local root="$1"
    mkdir -p "${root}/components/player" "${root}/components/translator" \
        "${root}/apps/web" "${root}/cmd/mytube" "${root}/scripts/workflow" \
        "${root}/tests/workflow"
    printf 'module fixture\n\ngo 1.22\n' >"${root}/go.mod"
    printf 'fixture license\n' >"${root}/LICENSE"
    printf 'package main\n\nfunc main() {}\n' >"${root}/cmd/mytube/main.go"
    printf 'module fixture\n\ngo 1.22\n' >"${root}/components/player/go.mod"
    printf 'cmake_minimum_required(VERSION 3.20)\n' >"${root}/components/translator/CMakeLists.txt"
    mkdir -p "${root}/apps/web/src/server"
    printf '{"name":"video-browser","version":"0.1.0"}\n' >"${root}/apps/web/package.json"
    printf '{"lockfileVersion":3}\n' >"${root}/apps/web/package-lock.json"
    printf 'export default {};\n' >"${root}/apps/web/src/server/server.mjs"
}

write_executable() {
    local path="$1"
    shift
    mkdir -p "$(dirname "${path}")"
    printf '%s\n' "$@" >"${path}"
    chmod +x "${path}"
}

make_fake_toolchain() {
    local root="$1" log="$2" bin tool source
    bin="${root}/bin"
    mkdir -p "${bin}"
    : >"${log}"

    for tool in basename cat chmod cp dirname grep head install mkdir mktemp mv pwd rm sed tar; do
        source="$(command -v "${tool}")"
        ln -s "${source}" "${bin}/${tool}"
    done
    ln -s "$(command -v bash)" "${bin}/bash"

    write_executable "${bin}/go" \
        '#!/usr/bin/env bash' \
        'if [[ "${1:-}" == version ]]; then printf "%s\n" "${FAKE_GO_VERSION:-go version go1.22.0 darwin/arm64}"; exit 0; fi' \
        'printf "%s|go|%s|GOCACHE=%s|GOPATH=%s\n" "$PWD" "$*" "${GOCACHE:-}" "${GOPATH:-}" >>"${FAKE_TOOL_LOG:?}"' \
        'if [[ "${1:-}" == build ]]; then' \
        '  output=""; target=""; previous=""' \
        '  for argument in "$@"; do if [[ "$previous" == -o ]]; then output="$argument"; else target="$argument"; fi; previous="$argument"; done' \
        '  case "$PWD" in' \
        '    */components/player) [[ "$target" == ./cmd/pp && "$output" == */bin/pp ]] || exit 1 ;;' \
        '    *) [[ "$target" == ./cmd/mytube && "$output" == */bin/mytube ]] || exit 1 ;;' \
        '  esac' \
        '  if [[ "$output" == */mytube ]]; then' \
        '    printf "%s\n" "#!/usr/bin/env bash" "printf \"%s|mytube|%s\\n\" \"\$PWD\" \"\$*\" >>\"\$FAKE_TOOL_LOG\"" >"$output"' \
        '  else' \
        '    printf "#!/usr/bin/env bash\nexit 0\n" >"$output"' \
        '  fi' \
        '  chmod +x "$output"' \
        'fi'

    write_executable "${bin}/node" \
        '#!/usr/bin/env bash' \
        'if [[ "${1:-}" == --version ]]; then printf "%s\n" "${FAKE_NODE_VERSION:-v22.12.0}"; exit 0; fi' \
        'printf "%s|node|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"'

    write_executable "${bin}/npm" \
        '#!/usr/bin/env bash' \
        'if [[ "${1:-}" == --version ]]; then printf "10.9.0\n"; exit 0; fi' \
        'printf "%s|npm|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
        'if [[ "${1:-}" == ci ]]; then mkdir -p "$PWD/node_modules"; fi' \
        'if [[ "${1:-}" == pack ]]; then' \
        '  pack_dir=""; previous=""' \
        '  for argument in "$@"; do if [[ "$previous" == --pack-destination ]]; then pack_dir="$argument"; fi; previous="$argument"; done' \
        '  count="${FAKE_NPM_PACK_COUNT:-1}"' \
        '  for ((index = 1; index <= count; index++)); do' \
        '    staging="${pack_dir}/fake-npm-package-${index}-$$"' \
        '    mkdir -p "${staging}/package/node_modules/express" "${staging}/package/src/server"' \
        '    printf "{\\"name\\":\\"video-browser\\"}\\n" >"${staging}/package/package.json"' \
        '    printf "module.exports = {};\\n" >"${staging}/package/node_modules/express/index.js"' \
        '    if [[ "${FAKE_NPM_PACK_MISSING_ENTRYPOINT:-0}" != 1 ]]; then printf "export default {};\\n" >"${staging}/package/src/server/server.mjs"; fi' \
        '    tar -czf "${pack_dir}/video-browser-${index}.tgz" -C "${staging}" package' \
        '    rm -rf -- "${staging}"' \
        '  done' \
        '  exit 0' \
        'fi' \
        'previous=""' \
        'for argument in "$@"; do' \
        '  if [[ "$previous" == --outDir ]]; then mkdir -p "$argument/assets"; printf "<html></html>\n" >"$argument/index.html"; printf "asset\n" >"$argument/assets/app.js"; fi' \
        '  previous="$argument"' \
        'done'

    write_executable "${bin}/cmake" \
        '#!/usr/bin/env bash' \
        'if [[ "${1:-}" == --version ]]; then printf "cmake version %s\n" "${FAKE_CMAKE_VERSION:-3.20.0}"; exit 0; fi' \
        'printf "%s|cmake|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
        'if [[ "${1:-}" == --build ]]; then mkdir -p "$2"; printf "#!/usr/bin/env bash\nexit 0\n" >"$2/video-translator"; chmod +x "$2/video-translator"; exit 0; fi' \
        'previous=""' \
        'for argument in "$@"; do if [[ "$previous" == -B ]]; then mkdir -p "$argument"; fi; previous="$argument"; done'

    write_executable "${bin}/ctest" \
        '#!/usr/bin/env bash' \
        'if [[ "${1:-}" == --version ]]; then printf "ctest version %s\n" "${FAKE_CTEST_VERSION:-3.20.0}"; exit 0; fi' \
        'printf "%s|ctest|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"'

    write_executable "${bin}/c++" \
        '#!/usr/bin/env bash' \
        'printf "%s|c++|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
        '[[ "${FAKE_SQLITE_PROBE_FAIL:-0}" != 1 ]] || exit 1' \
        'previous=""' \
        'for argument in "$@"; do if [[ "$previous" == -o ]]; then : >"$argument"; fi; previous="$argument"; done'

    for tool in mpv ffmpeg ffprobe whisper-cli llama-server; do
        write_executable "${bin}/${tool}" \
            '#!/usr/bin/env bash' \
            'exit 0'
    done

    write_executable "${bin}/uname" \
        '#!/usr/bin/env bash' \
        'printf "%s\n" "${FAKE_UNAME:-Darwin}"'

    write_executable "${bin}/brew" \
        '#!/usr/bin/env bash' \
        'printf "%s|brew|%s\n" "$PWD" "$*" >>"${FAKE_TOOL_LOG:?}"' \
        '[[ "${1:-}" == install ]] || exit 0' \
        'bin="$(cd "$(dirname "$0")" && pwd)"' \
        'shift' \
        'for formula in "$@"; do' \
        '  case "$formula" in' \
        '    whisper-cpp) printf "#!/usr/bin/env bash\nexit 0\n" >"$bin/whisper-cli"; chmod +x "$bin/whisper-cli" ;;' \
        '    llama.cpp) printf "#!/usr/bin/env bash\nexit 0\n" >"$bin/llama-server"; chmod +x "$bin/llama-server" ;;' \
        '    ffmpeg) printf "#!/usr/bin/env bash\nexit 0\n" >"$bin/ffmpeg"; cp "$bin/ffmpeg" "$bin/ffprobe"; chmod +x "$bin/ffmpeg" "$bin/ffprobe" ;;' \
        '  esac' \
        'done'

    printf '%s\n' "${bin}"
}
