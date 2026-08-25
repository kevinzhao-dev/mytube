#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

workflow_tests="${MYTUBE_WORKFLOW_TEST_COMMAND:-${REPO_ROOT}/tests/workflow/run.sh}"
component_tests="${MYTUBE_COMPONENT_TEST_COMMAND:-${REPO_ROOT}/scripts/test-components.sh}"
test_state_dir="$(mktemp -d "${TMPDIR:-/tmp}/mytube-test-state.XXXXXX")"

cleanup_test_state() {
    rm -rf -- "${test_state_dir}"
}
trap cleanup_test_state EXIT

(cd "${REPO_ROOT}" && git status --porcelain=v1 --untracked-files=all) \
    >"${test_state_dir}/before"

command_status=0
if "${workflow_tests}"; then
    if "${component_tests}"; then
        :
    else
        command_status=$?
    fi
else
    command_status=$?
fi

(cd "${REPO_ROOT}" && git status --porcelain=v1 --untracked-files=all) \
    >"${test_state_dir}/after"

if ! cmp -s "${test_state_dir}/before" "${test_state_dir}/after"; then
    diff -u "${test_state_dir}/before" "${test_state_dir}/after" || true
    workflow_fail 'Git working tree changed during make test'
fi

exit "${command_status}"
