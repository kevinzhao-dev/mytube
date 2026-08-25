#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
test_script="${REPO_ROOT}/scripts/workflow/test.sh"

new_repo_case() {
    local name="$1"
    case_root="${test_root}/${name}"
    fixture="${case_root}/fixture repo"
    order_log="${case_root}/order.log"
    output="${case_root}/output.txt"
    workflow_command="${case_root}/workflow-command"
    component_command="${case_root}/component-command"
    make_fixture_repo "${fixture}"
    printf 'original\n' >"${fixture}/tracked.txt"
    git -C "${fixture}" init -q
    git -C "${fixture}" config user.name 'Workflow Test'
    git -C "${fixture}" config user.email 'workflow@example.invalid'
    git -C "${fixture}" add .
    git -C "${fixture}" commit -qm baseline
    printf 'dirty\n' >"${fixture}/tracked.txt"
    printf 'preexisting\n' >"${fixture}/preexisting.txt"
    : >"${order_log}"
}

run_test_wrapper() {
    without_workflow_env MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${fixture}/build" JOBS=2 \
        MYTUBE_WORKFLOW_TEST_COMMAND="${workflow_command}" \
        MYTUBE_COMPONENT_TEST_COMMAND="${component_command}" \
        FAKE_ORDER_LOG="${order_log}" POLLUTION_PATH="${fixture}/pollution.txt" \
        "${test_script}" >"${output}" 2>&1
}

new_repo_case preserves-preexisting-status
write_executable "${workflow_command}" '#!/usr/bin/env bash' 'printf "workflow\n" >>"${FAKE_ORDER_LOG:?}"'
write_executable "${component_command}" '#!/usr/bin/env bash' 'printf "component\n" >>"${FAKE_ORDER_LOG:?}"'
before="$(git -C "${fixture}" status --porcelain=v1 --untracked-files=all)"
run_test_wrapper
after="$(git -C "${fixture}" status --porcelain=v1 --untracked-files=all)"
assert_equals 'workflow
component' "$(cat "${order_log}")" 'workflow then component order'
assert_equals "${before}" "${after}" 'pre-existing Git status'

new_repo_case detects-pollution
write_executable "${workflow_command}" '#!/usr/bin/env bash' 'printf "workflow\n" >>"${FAKE_ORDER_LOG:?}"'
write_executable "${component_command}" \
    '#!/usr/bin/env bash' \
    'printf "component\n" >>"${FAKE_ORDER_LOG:?}"' \
    'printf "pollution\n" >"${POLLUTION_PATH:?}"'
if run_test_wrapper; then fail 'new Git pollution should fail make test'; fi
assert_contains "${output}" 'Git working tree changed during make test'
assert_contains "${output}" 'pollution.txt'

new_repo_case propagates-workflow-failure
write_executable "${workflow_command}" \
    '#!/usr/bin/env bash' \
    'printf "workflow\n" >>"${FAKE_ORDER_LOG:?}"' \
    'exit 23'
write_executable "${component_command}" '#!/usr/bin/env bash' 'printf "component\n" >>"${FAKE_ORDER_LOG:?}"'
set +e
run_test_wrapper
wrapper_status=$?
set -e
assert_equals 23 "${wrapper_status}" 'workflow failure status'
assert_equals workflow "$(cat "${order_log}")" 'component skipped after workflow failure'

printf 'PASS: top-level test orchestration and Git guard\n'
