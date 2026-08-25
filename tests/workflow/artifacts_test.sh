#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
build_script="${REPO_ROOT}/scripts/workflow/build.sh"

new_case() {
    local name="$1"
    case_root="${test_root}/${name}"
    fixture="${case_root}/fixture repo"
    tool_log="${case_root}/tools.log"
    output="${case_root}/output.txt"
    build_dir="${fixture}/build output"
    make_fixture_repo "${fixture}"
    write_executable "${fixture}/components/translator/scripts/run.sh" \
        '#!/usr/bin/env bash' 'printf "runner\n"'
    mkdir -p "${fixture}/components/translator/scripts"
    printf 'terminal helper\n' \
        >"${fixture}/components/translator/scripts/lib-terminal-ui.sh"
    printf 'endpoint broker helper\n' \
        >"${fixture}/components/translator/scripts/lib-endpoint-broker.sh"
    fake_bin="$(make_fake_toolchain "${case_root}/toolchain" "${tool_log}")"
}

run_build() {
    without_workflow_env PATH="${fake_bin}" FAKE_TOOL_LOG="${tool_log}" \
        MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" JOBS=5 \
        "${build_script}" >"${output}" 2>&1
}

new_case exact-root-artifacts
mkdir -p "${fixture}/apps/web/node_modules"
run_build
assert_executable "${build_dir}/bin/mytube"
assert_executable "${build_dir}/bin/pp"
assert_executable "${build_dir}/translator/video-translator"
assert_executable "${build_dir}/translator-runner/run.sh"
assert_file "${build_dir}/translator-runner/lib-terminal-ui.sh"
assert_file "${build_dir}/translator-runner/lib-endpoint-broker.sh"
assert_file "${build_dir}/web/index.html"
assert_file "${build_dir}/web/assets/app.js"
assert_file "${build_dir}/browser-runtime/src/server/server.mjs"
assert_file_content "${build_dir}/browser-runtime/LICENSE" 'fixture license'
assert_dir "${build_dir}/browser-runtime/node_modules/express"
assert_absent "${build_dir}/browser-runtime/node_modules/vite"
assert_file "${build_dir}/.mytube-build-root"
assert_equals 755 "$(file_mode "${build_dir}/translator-runner/run.sh")" \
    'Translator runner mode'
assert_equals 644 "$(file_mode "${build_dir}/translator-runner/lib-terminal-ui.sh")" \
    'Translator terminal helper mode'
assert_equals 644 "$(file_mode "${build_dir}/translator-runner/lib-endpoint-broker.sh")" \
    'Translator endpoint broker helper mode'
assert_file_content "${build_dir}/translator-runner/run.sh" \
    '#!/usr/bin/env bash
printf "runner\n"'
assert_file_content "${build_dir}/translator-runner/lib-terminal-ui.sh" 'terminal helper'
assert_file_content "${build_dir}/translator-runner/lib-endpoint-broker.sh" \
    'endpoint broker helper'
assert_contains "${tool_log}" "${fixture}|go|build -o ${build_dir}/bin/mytube ./cmd/mytube|GOCACHE=${build_dir}/cache/go-build|GOPATH=${build_dir}/cache/go-path"
assert_contains "${tool_log}" "${fixture}/components/player|go|build -o ${build_dir}/bin/pp ./cmd/pp|GOCACHE=${build_dir}/cache/go-build|GOPATH=${build_dir}/cache/go-path"
assert_contains "${tool_log}" "cmake|-S ${fixture}/components/translator -B ${build_dir}/translator -DCMAKE_BUILD_TYPE=Release"
assert_contains "${tool_log}" "cmake|--build ${build_dir}/translator -j 5"
assert_contains "${tool_log}" "${fixture}/apps/web|npm|run build -- --outDir ${build_dir}/web --emptyOutDir"
for forbidden in components/player/bin components/translator/build apps/web/dist; do
    if grep -F -- "${forbidden}" "${tool_log}" >/dev/null; then
        fail "build used legacy artifact path: ${forbidden}"
    fi
done

new_case missing-browser-dependencies
if run_build; then fail 'build should fail when apps/web/node_modules is absent'; fi
assert_contains "${output}" 'apps/web/node_modules is missing; run make bootstrap'
assert_equals '' "$(cat "${tool_log}")" 'missing node_modules must fail before builds'
assert_absent "${build_dir}"

for unsafe_root in components apps .git; do
    new_case "reject-${unsafe_root#.}"
    mkdir -p "${fixture}/apps/web/node_modules" "${fixture}/${unsafe_root}"
    printf 'source-sentinel\n' >"${fixture}/${unsafe_root}/source-sentinel"
    build_dir="${fixture}/${unsafe_root}"
    if run_build; then fail "build should reject source-owned BUILD_DIR=${unsafe_root}"; fi
    assert_file_content "${fixture}/${unsafe_root}/source-sentinel" source-sentinel
    assert_contains "${output}" 'BUILD_DIR'
done

new_case reject-unowned-existing-directory
mkdir -p "${fixture}/apps/web/node_modules" "${build_dir}"
printf 'not-owned\n' >"${build_dir}/source-sentinel"
if run_build; then fail 'build should reject a non-empty unmarked BUILD_DIR'; fi
assert_file_content "${build_dir}/source-sentinel" not-owned
assert_contains "${output}" 'not owned by MyTube'

new_case reject-source-alias
mkdir -p "${fixture}/apps/web/node_modules"
ln -s "${fixture}/components" "${fixture}/source-alias"
build_dir="${fixture}/source-alias/build"
if run_build; then fail 'build should reject a BUILD_DIR that aliases a source tree'; fi
assert_absent "${fixture}/components/build"
assert_contains "${output}" 'BUILD_DIR'

new_case reject-final-symlink-with-trailing-slash
mkdir -p "${fixture}/apps/web/node_modules" "${case_root}/outside-build"
ln -s "${case_root}/outside-build" "${fixture}/build-link"
build_dir="${fixture}/build-link/"
if run_build; then fail 'build should reject a trailing-slash BUILD_DIR symlink'; fi
assert_absent "${case_root}/outside-build/.mytube-build-root"
assert_contains "${output}" 'BUILD_DIR'

printf 'PASS: unified root artifact contract\n'
