#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
package_script="${REPO_ROOT}/scripts/workflow/package-browser-runtime.sh"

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

run_package() {
    without_workflow_env PATH="${fake_bin}" FAKE_TOOL_LOG="${tool_log}" \
        MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" JOBS=2 \
        FAKE_NPM_PACK_COUNT="${FAKE_NPM_PACK_COUNT:-}" \
        FAKE_NPM_PACK_MISSING_ENTRYPOINT="${FAKE_NPM_PACK_MISSING_ENTRYPOINT:-}" \
        "${package_script}" >"${output}" 2>&1
}

new_case package-runtime
mkdir -p "${fixture}/apps/web/node_modules"
run_package
assert_file "${build_dir}/browser-runtime/package.json"
assert_file_content "${build_dir}/browser-runtime/LICENSE" 'fixture license'
assert_file "${build_dir}/browser-runtime/src/server/server.mjs"
assert_dir "${build_dir}/browser-runtime/node_modules/express"
assert_absent "${build_dir}/browser-runtime/node_modules/vite"
assert_contains "${tool_log}" "${fixture}/apps/web|npm|pack --pack-destination"

new_case missing-browser-dependencies
if run_package; then fail 'packaging should fail when apps/web/node_modules is absent'; fi
assert_contains "${output}" 'apps/web/node_modules is missing; run make bootstrap'
assert_absent "${build_dir}/browser-runtime"

new_case zero-archives
mkdir -p "${fixture}/apps/web/node_modules"
if FAKE_NPM_PACK_COUNT=0 run_package; then fail 'packaging should fail when npm pack produces zero archives'; fi
assert_contains "${output}" 'Browser runtime pack must produce exactly one archive; found 0'
assert_absent "${build_dir}/browser-runtime/src/server/server.mjs"

new_case multiple-archives
mkdir -p "${fixture}/apps/web/node_modules"
if FAKE_NPM_PACK_COUNT=2 run_package; then fail 'packaging should fail when npm pack produces two archives'; fi
assert_contains "${output}" 'Browser runtime pack must produce exactly one archive; found 2'
assert_absent "${build_dir}/browser-runtime/src/server/server.mjs"

new_case missing-entrypoint
mkdir -p "${fixture}/apps/web/node_modules"
if FAKE_NPM_PACK_MISSING_ENTRYPOINT=1 run_package; then fail 'packaging should fail when packed server entrypoint is absent'; fi
assert_contains "${output}" 'packed Browser runtime is missing server.mjs'
assert_absent "${build_dir}/browser-runtime/src/server/server.mjs"

new_case preserve-existing-runtime-on-failed-validation
mkdir -p "${fixture}/apps/web/node_modules" "${build_dir}/browser-runtime"
printf 'mytube-build-root-v1\n' >"${build_dir}/.mytube-build-root"
printf 'known-good-runtime\n' >"${build_dir}/browser-runtime/runtime-marker"
if FAKE_NPM_PACK_MISSING_ENTRYPOINT=1 run_package; then fail 'packaging should fail when packed server entrypoint is absent'; fi
assert_contains "${output}" 'packed Browser runtime is missing server.mjs'
assert_file_content "${build_dir}/browser-runtime/runtime-marker" known-good-runtime

printf 'PASS: browser runtime packaging contract\n'
