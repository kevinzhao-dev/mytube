#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
bootstrap_script="${REPO_ROOT}/scripts/workflow/bootstrap.sh"
unset INSTALL_SYSTEM_DEPS_VALUE FAKE_NODE_VERSION_VALUE \
    FAKE_SQLITE_PROBE_FAIL_VALUE FAKE_UNAME_VALUE

new_case() {
    local name="$1"
    case_root="${test_root}/${name}"
    fixture="${case_root}/fixture repo"
    tool_log="${case_root}/tools.log"
    output="${case_root}/output.txt"
    build_dir="${fixture}/build output"
    make_fixture_repo "${fixture}"
    fake_bin="$(make_fake_toolchain "${case_root}/toolchain" "${tool_log}")"
}

run_bootstrap() {
    without_workflow_env PATH="${fake_bin}" CXX=c++ FAKE_TOOL_LOG="${tool_log}" \
        MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" JOBS=2 \
        INSTALL_SYSTEM_DEPS="${INSTALL_SYSTEM_DEPS_VALUE:-}" \
        FAKE_NODE_VERSION="${FAKE_NODE_VERSION_VALUE:-v22.12.0}" \
        FAKE_SQLITE_PROBE_FAIL="${FAKE_SQLITE_PROBE_FAIL_VALUE:-0}" \
        FAKE_UNAME="${FAKE_UNAME_VALUE:-Darwin}" \
        "${bootstrap_script}" >"${output}" 2>&1
}

new_case successful-bootstrap
run_bootstrap
assert_dir "${fixture}/apps/web/node_modules"
assert_dir "${build_dir}/translator"
assert_contains "${tool_log}" "${fixture}/apps/web|npm|ci"
assert_contains "${tool_log}" "cmake|-S ${fixture}/components/translator -B ${build_dir}/translator -DCMAKE_BUILD_TYPE=Release"
if grep -F '|brew|' "${tool_log}" >/dev/null; then fail 'successful bootstrap should not run brew'; fi

new_case inherited-compiler-override
export CXX=/definitely/not/a/compiler
run_bootstrap
unset CXX
assert_dir "${fixture}/apps/web/node_modules"
assert_dir "${build_dir}/translator"

new_case missing-no-opt-in
rm "${fake_bin}/whisper-cli"
if run_bootstrap; then fail 'missing whisper-cli should fail without opt-in'; fi
assert_contains "${output}" 'whisper-cli'
assert_contains "${output}" 'Homebrew formulae: whisper-cpp'
assert_contains "${output}" 'Run: brew install whisper-cpp'
if grep -F '|npm|ci' "${tool_log}" >/dev/null; then fail 'npm ran before dependency validation'; fi
if grep -F '|cmake|-S' "${tool_log}" >/dev/null; then fail 'CMake ran before dependency validation'; fi
if grep -F '|brew|' "${tool_log}" >/dev/null; then fail 'brew ran without opt-in'; fi

new_case missing-llama-server
rm "${fake_bin}/llama-server"
if run_bootstrap; then fail 'missing llama-server should fail without opt-in'; fi
assert_contains "${output}" 'llama-server'
assert_contains "${output}" 'Homebrew formulae: llama.cpp'
assert_contains "${output}" 'Run: brew install llama.cpp'

new_case opt-in-llama-server
rm "${fake_bin}/llama-server"
INSTALL_SYSTEM_DEPS_VALUE=1
run_bootstrap
unset INSTALL_SYSTEM_DEPS_VALUE
assert_equals 1 "$(grep -c '|brew|install llama.cpp$' "${tool_log}")" 'one llama.cpp Homebrew call'
assert_executable "${fake_bin}/llama-server"

new_case invalid-node-version
FAKE_NODE_VERSION_VALUE=v20.18.9
if run_bootstrap; then fail 'unsupported Node version should fail'; fi
unset FAKE_NODE_VERSION_VALUE
assert_contains "${output}" 'Node.js v20.18.9'
assert_contains "${output}" 'Run: brew install node'

new_case missing-compiler
rm "${fake_bin}/c++"
if run_bootstrap; then fail 'missing C++ compiler should fail'; fi
assert_contains "${output}" 'C++ compiler'
assert_contains "${output}" 'xcode-select --install'
if grep -F 'brew install' "${output}" >/dev/null; then fail 'compiler-only failure should not print an empty brew command'; fi

new_case missing-sqlite-development
FAKE_SQLITE_PROBE_FAIL_VALUE=1
if run_bootstrap; then fail 'failed SQLite compile/link probe should fail'; fi
unset FAKE_SQLITE_PROBE_FAIL_VALUE
assert_contains "${output}" 'SQLite3 development files'
assert_contains "${output}" 'Run: brew install sqlite'

new_case deduplicated-formula
rm "${fake_bin}/ffmpeg" "${fake_bin}/ffprobe"
if run_bootstrap; then fail 'missing ffmpeg tools should fail'; fi
assert_contains "${output}" 'ffmpeg'
assert_contains "${output}" 'ffprobe'
assert_contains "${output}" 'Run: brew install ffmpeg'
assert_equals 1 "$(grep -c '^Run: brew install ffmpeg$' "${output}")" 'deduplicated ffmpeg formula'

new_case opt-in-homebrew
rm "${fake_bin}/whisper-cli"
INSTALL_SYSTEM_DEPS_VALUE=1
run_bootstrap
unset INSTALL_SYSTEM_DEPS_VALUE
assert_equals 1 "$(grep -c '|brew|install whisper-cpp$' "${tool_log}")" 'one Homebrew call'
assert_contains "${tool_log}" "${fixture}/apps/web|npm|ci"
assert_dir "${build_dir}/translator"

new_case missing-homebrew
rm "${fake_bin}/whisper-cli" "${fake_bin}/brew"
INSTALL_SYSTEM_DEPS_VALUE=1
if run_bootstrap; then fail 'opt-in without Homebrew should fail'; fi
unset INSTALL_SYSTEM_DEPS_VALUE
assert_contains "${output}" 'https://brew.sh/'

new_case non-macos-opt-in
rm "${fake_bin}/whisper-cli"
INSTALL_SYSTEM_DEPS_VALUE=1
FAKE_UNAME_VALUE=Linux
if run_bootstrap; then fail 'non-macOS opt-in should not mutate packages'; fi
unset INSTALL_SYSTEM_DEPS_VALUE FAKE_UNAME_VALUE
assert_contains "${output}" 'supported only on macOS'
if grep -F '|brew|' "${tool_log}" >/dev/null; then fail 'brew ran on non-macOS'; fi

new_case invalid-install-flag
INSTALL_SYSTEM_DEPS_VALUE=yes
if run_bootstrap; then fail 'invalid install flag should fail'; fi
unset INSTALL_SYSTEM_DEPS_VALUE
assert_contains "${output}" 'INSTALL_SYSTEM_DEPS must be unset or 1'
assert_equals '' "$(cat "${tool_log}")" 'invalid flag must fail before dependency commands'

printf 'PASS: safe bootstrap dependency contract\n'
