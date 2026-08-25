#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
clean_script="${REPO_ROOT}/scripts/workflow/clean.sh"

new_case() {
    local name="$1"
    case_root="${test_root}/${name}"
    fixture="${case_root}/fixture repo"
    build_dir="${fixture}/root build"
    prefix="${case_root}/install prefix"
    video_library="${case_root}/video library"
    outside="${case_root}/outside"
    output="${case_root}/output.txt"
    make_fixture_repo "${fixture}"
    mkdir -p "${outside}"
}

populate_removable_outputs() {
    local path
    for path in \
        "${build_dir}" \
        "${fixture}/components/player/bin" \
        "${fixture}/components/player/.gocache" \
        "${fixture}/components/player/.gopath" \
        "${fixture}/components/translator/build" \
        "${fixture}/apps/web/dist"; do
        mkdir -p "${path}"
        printf 'generated\n' >"${path}/generated.txt"
    done
}

run_clean() {
    without_workflow_env MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" PREFIX="${prefix}" JOBS=2 \
        "${clean_script}" >"${output}" 2>&1
}

new_case exact-allowlist
populate_removable_outputs
printf 'mytube-build-root-v1\n' >"${build_dir}/.mytube-build-root"
mkdir -p "${fixture}/apps/web/node_modules" "${fixture}/apps/web/data" \
    "${fixture}/apps/web/.cache" "${fixture}/apps/web/logs" "${fixture}/apps/web/config" \
    "${prefix}" "${video_library}/.mytube/thumbnails"
printf 'dependency\n' >"${fixture}/apps/web/node_modules/keep"
printf 'data\n' >"${fixture}/apps/web/data/keep"
printf 'cache\n' >"${fixture}/apps/web/.cache/keep"
printf 'logs\n' >"${fixture}/apps/web/logs/keep"
printf 'config\n' >"${fixture}/apps/web/config/local.json"
printf 'installed\n' >"${prefix}/keep"
printf 'index\n' >"${video_library}/.mytube/index.json"
printf 'state\n' >"${video_library}/.mytube/user-state.json"
printf 'thumb\n' >"${video_library}/.mytube/thumbnails/keep"
printf 'outside\n' >"${outside}/keep"

run_clean
for removed in \
    "${build_dir}" \
    "${fixture}/components/player/bin" \
    "${fixture}/components/player/.gocache" \
    "${fixture}/components/player/.gopath" \
    "${fixture}/components/translator/build" \
    "${fixture}/apps/web/dist"; do
    assert_absent "${removed}"
done
assert_file_content "${fixture}/apps/web/node_modules/keep" dependency
assert_file_content "${fixture}/apps/web/data/keep" data
assert_file_content "${fixture}/apps/web/.cache/keep" cache
assert_file_content "${fixture}/apps/web/logs/keep" logs
assert_file_content "${fixture}/apps/web/config/local.json" config
assert_file_content "${prefix}/keep" installed
assert_file_content "${video_library}/.mytube/index.json" index
assert_file_content "${video_library}/.mytube/user-state.json" state
assert_file_content "${video_library}/.mytube/thumbnails/keep" thumb
assert_file_content "${outside}/keep" outside
run_clean

assert_rejected_before_cleanup() {
    local description="$1"
    if run_clean; then fail "unsafe BUILD_DIR should fail: ${description}"; fi
    [[ -s "${output}" ]] || fail "unsafe BUILD_DIR should explain rejection: ${description}"
    assert_file_content "${fixture}/components/player/bin/generated.txt" generated
    assert_file_content "${outside}/keep" outside
}

new_case direct-external-build-dir
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${outside}/build"
printf 'outside-build\n' >"${outside}/build/keep"
build_dir="${outside}/build"
assert_rejected_before_cleanup direct-external
assert_file_content "${outside}/build/keep" outside-build

new_case lexical-traversal
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${fixture}/nested" "${outside}/build"
printf 'outside-build\n' >"${outside}/build/keep"
build_dir="${fixture}/nested/../../outside/build"
assert_rejected_before_cleanup lexical-traversal
assert_file_content "${outside}/build/keep" outside-build

new_case symlinked-parent
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${outside}/build"
printf 'outside-build\n' >"${outside}/build/keep"
ln -s "${outside}" "${fixture}/escape-link"
build_dir="${fixture}/escape-link/build"
assert_rejected_before_cleanup symlinked-parent
assert_file_content "${outside}/build/keep" outside-build

for unsafe_root in components apps .git; do
    new_case "owned-source-${unsafe_root#.}"
    populate_removable_outputs
    mkdir -p "${fixture}/${unsafe_root}"
    printf 'source-sentinel\n' >"${fixture}/${unsafe_root}/source-sentinel"
    printf 'outside\n' >"${outside}/keep"
    build_dir="${fixture}/${unsafe_root}"
    assert_rejected_before_cleanup "source-owned-${unsafe_root}"
    assert_file_content "${fixture}/${unsafe_root}/source-sentinel" source-sentinel
done

new_case unowned-existing-build-root
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
printf 'not-owned\n' >"${build_dir}/source-sentinel"
assert_rejected_before_cleanup unowned-existing
assert_file_content "${build_dir}/source-sentinel" not-owned

new_case final-component-symlink
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${outside}/build"
printf 'outside-build\n' >"${outside}/build/keep"
rm -rf -- "${build_dir}"
ln -s "${outside}/build" "${build_dir}"
assert_rejected_before_cleanup final-symlink
assert_file_content "${outside}/build/keep" outside-build

new_case source-tree-alias
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${fixture}/components/build"
printf 'mytube-build-root-v1\n' >"${fixture}/components/build/.mytube-build-root"
printf 'source-build\n' >"${fixture}/components/build/source-sentinel"
ln -s "${fixture}/components" "${fixture}/source-alias"
build_dir="${fixture}/source-alias/build"
assert_rejected_before_cleanup source-tree-alias
assert_file_content "${fixture}/components/build/source-sentinel" source-build

new_case final-component-symlink-with-trailing-slash
populate_removable_outputs
printf 'outside\n' >"${outside}/keep"
mkdir -p "${outside}/build"
printf 'mytube-build-root-v1\n' >"${outside}/build/.mytube-build-root"
printf 'outside-build\n' >"${outside}/build/keep"
rm -rf -- "${build_dir}"
ln -s "${outside}/build" "${build_dir}"
build_dir="${build_dir}/"
assert_rejected_before_cleanup final-symlink-trailing-slash
assert_file_content "${outside}/build/keep" outside-build

printf 'PASS: strict clean allowlist and preservation\n'
