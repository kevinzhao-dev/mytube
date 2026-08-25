#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
fixture="${test_root}/fixture repo"
fake_workflow="${test_root}/fake workflow"
workflow_log="${test_root}/workflow.log"
make_fixture_repo "${fixture}"

for target in bootstrap build test install clean; do
    write_executable "${fake_workflow}/${target}.sh" \
        '#!/usr/bin/env bash' \
        'set -euo pipefail' \
        'printf "%s|%s|%s|%s|%s|%s|%s|%s\n" "$(basename "$0" .sh)" "${BUILD_DIR}" "${PREFIX}" "${BINDIR}" "${LIBEXECDIR}" "${DATADIR}" "${JOBS}" "${INSTALL_SYSTEM_DEPS:-}" >>"${WORKFLOW_LOG:?}"'
done

: >"${workflow_log}"
WORKFLOW_LOG="${workflow_log}" make -s -f "${REPO_ROOT}/Makefile" \
    WORKFLOW_DIR="${fake_workflow}" \
    BUILD_DIR="${test_root}/build output" \
    PREFIX="${test_root}/install prefix" \
    BINDIR="${test_root}/custom bin" \
    LIBEXECDIR="${test_root}/custom libexec" \
    DATADIR="${test_root}/custom data" \
    JOBS=7 INSTALL_SYSTEM_DEPS=1 \
    bootstrap build test clean

expected_line="${test_root}/build output|${test_root}/install prefix|${test_root}/custom bin|${test_root}/custom libexec|${test_root}/custom data|7|1"
assert_equals "bootstrap|${expected_line}
build|${expected_line}
test|${expected_line}
clean|${expected_line}" "$(cat "${workflow_log}")" "explicit Make target order and variables"

: >"${workflow_log}"
WORKFLOW_LOG="${workflow_log}" make -s -f "${REPO_ROOT}/Makefile" \
    WORKFLOW_DIR="${fake_workflow}" \
    BUILD_DIR="${test_root}/build output" \
    PREFIX="${test_root}/install prefix" \
    BINDIR="${test_root}/custom bin" \
    LIBEXECDIR="${test_root}/custom libexec" \
    DATADIR="${test_root}/custom data" \
    JOBS=7 INSTALL_SYSTEM_DEPS=1 install
assert_equals "build|${expected_line}
install|${expected_line}" "$(cat "${workflow_log}")" "install build prerequisite"

: >"${workflow_log}"
fake_home="${test_root}/home directory"
mkdir -p "${fake_home}"
without_workflow_env \
    HOME="${fake_home}" WORKFLOW_LOG="${workflow_log}" \
    make -s -f "${REPO_ROOT}/Makefile" WORKFLOW_DIR="${fake_workflow}" bootstrap
assert_equals "bootstrap|${REPO_ROOT}/.build|${fake_home}/.local|${fake_home}/.local/bin|${fake_home}/.local/libexec/mytube|${fake_home}/.local/share/mytube||" \
    "$(cat "${workflow_log}")" "default Make variables"

help_output="${test_root}/help.txt"
make -s -f "${REPO_ROOT}/Makefile" help >"${help_output}"
for expected in bootstrap build test install clean BUILD_DIR PREFIX BINDIR LIBEXECDIR DATADIR JOBS INSTALL_SYSTEM_DEPS; do
    assert_contains "${help_output}" "${expected}"
done

common_script="${REPO_ROOT}/scripts/workflow/common.sh"
common_output="$(without_workflow_env MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR='build output' \
    PREFIX="${test_root}/install prefix" JOBS=3 INSTALL_SYSTEM_DEPS=1 \
    bash -c 'source "$1"; printf "%s|%s|%s|%s|%s|%s|%s\n" "$REPO_ROOT" "$BUILD_DIR" "$PREFIX" "$BINDIR" "$LIBEXECDIR" "$DATADIR" "$JOBS"' \
    _ "${common_script}")"
assert_equals "${fixture}|${fixture}/build output|${test_root}/install prefix|${test_root}/install prefix/bin|${test_root}/install prefix/libexec/mytube|${test_root}/install prefix/share/mytube|3" \
    "${common_output}" "shared path normalization"

without_workflow_env MYTUBE_REPO_ROOT="${fixture}" bash -c '
    source "$1"
    version_at_least 1.22.0 1.22.0
    version_at_least 2.0.0 1.99.99
    ! version_at_least 1.21.9 1.22.0
    node_version_supported 20.19.0
    node_version_supported 22.12.0
    node_version_supported 23.0.0
    ! node_version_supported 20.18.9
    ! node_version_supported 21.9.0
' _ "${common_script}"

if without_workflow_env MYTUBE_REPO_ROOT="${fixture}" INSTALL_SYSTEM_DEPS=yes bash -c 'source "$1"' _ "${common_script}" 2>"${test_root}/invalid-flag.txt"; then
    fail 'INSTALL_SYSTEM_DEPS=yes should fail'
fi
assert_contains "${test_root}/invalid-flag.txt" 'INSTALL_SYSTEM_DEPS'

if without_workflow_env MYTUBE_REPO_ROOT="${fixture}" JOBS=0 bash -c 'source "$1"' _ "${common_script}" 2>"${test_root}/invalid-jobs.txt"; then
    fail 'JOBS=0 should fail'
fi
assert_contains "${test_root}/invalid-jobs.txt" 'JOBS'

printf 'PASS: root Make and shared shell contract\n'
