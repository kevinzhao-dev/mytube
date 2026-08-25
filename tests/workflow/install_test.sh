#!/usr/bin/env bash
set -euo pipefail

test_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${test_dir}/test_helpers.sh"

test_root="$(make_test_root)"
trap 'rm -rf -- "${test_root}"' EXIT
install_script="${REPO_ROOT}/scripts/workflow/install.sh"
manifest_writer="${REPO_ROOT}/scripts/workflow/write-runtime-manifest.mjs"
unset INSTALL_TEST_PATH

new_case() {
    local name="$1"
    case_root="${test_root}/${name}"
    fixture="${case_root}/fixture repo"
    build_dir="${fixture}/build output"
    prefix="${case_root}/install prefix"
    install_bindir="${prefix}/bin"
    install_libexecdir="${prefix}/libexec/mytube"
    install_datadir="${prefix}/share/mytube"
    fake_home="${case_root}/home"
    video_library="${case_root}/video library"
    output="${case_root}/output.txt"
    make_fixture_repo "${fixture}"
    ln -s "${manifest_writer}" "${fixture}/scripts/workflow/write-runtime-manifest.mjs"
    mkdir -p "${build_dir}/bin" "${build_dir}/translator" \
        "${build_dir}/translator-runner" "${build_dir}/web/assets" \
        "${build_dir}/browser-runtime/src/server" \
        "${build_dir}/browser-runtime/node_modules/express"
    write_executable "${build_dir}/bin/pp" '#!/usr/bin/env bash' 'printf "new-player\n"'
    write_executable "${build_dir}/bin/mytube" '#!/usr/bin/env bash' 'printf "new-mytube\n"'
    write_executable "${build_dir}/translator/video-translator" \
        '#!/usr/bin/env bash' 'printf "new-translator\n"'
    write_executable "${build_dir}/translator-runner/run.sh" \
        '#!/usr/bin/env bash' 'printf "new-runner\n"'
    printf 'new-terminal-helper\n' \
        >"${build_dir}/translator-runner/lib-terminal-ui.sh"
    printf 'new-endpoint-broker-helper\n' \
        >"${build_dir}/translator-runner/lib-endpoint-broker.sh"
    printf '{"name":"video-browser"}\n' >"${build_dir}/browser-runtime/package.json"
    printf 'fixture license\n' >"${build_dir}/browser-runtime/LICENSE"
    printf 'export default "new-browser";\n' >"${build_dir}/browser-runtime/src/server/server.mjs"
    printf 'module.exports = "new-express";\n' \
        >"${build_dir}/browser-runtime/node_modules/express/index.js"
    printf 'new-web\n' >"${build_dir}/web/index.html"
    printf 'new-asset\n' >"${build_dir}/web/assets/app.js"
}

seed_existing_install() {
    existing_snapshot="${case_root}/existing install snapshot"
    mkdir -p "${prefix}" "${install_bindir}" \
        "${install_libexecdir}/translator" \
        "${install_libexecdir}/browser/src/server" \
        "${install_libexecdir}/browser/node_modules/old-dependency" \
        "${install_datadir}/web" "${existing_snapshot}" \
        "${fake_home}/Library/LaunchAgents" "${video_library}/.mytube/thumbnails"
    printf 'old-player\n' >"${install_bindir}/pp"
    chmod 0755 "${install_bindir}/pp"
    printf 'old-mytube\n' >"${install_bindir}/mytube"
    chmod 0755 "${install_bindir}/mytube"
    printf '{"schemaVersion":0,"sentinel":"old-manifest"}\n' \
        >"${install_bindir}/mytube.runtime.json"
    chmod 0644 "${install_bindir}/mytube.runtime.json"
    printf 'old-translator\n' >"${install_libexecdir}/video-translator"
    chmod 0755 "${install_libexecdir}/video-translator"
    printf 'old-runner\n' >"${install_libexecdir}/translator/run.sh"
    chmod 0755 "${install_libexecdir}/translator/run.sh"
    printf 'old-terminal-helper\n' \
        >"${install_libexecdir}/translator/lib-terminal-ui.sh"
    printf 'old-endpoint-broker-helper\n' \
        >"${install_libexecdir}/translator/lib-endpoint-broker.sh"
    printf '{"name":"old-browser"}\n' >"${install_libexecdir}/browser/package.json"
    printf 'export default "old-browser";\n' \
        >"${install_libexecdir}/browser/src/server/server.mjs"
    printf 'old-dependency\n' \
        >"${install_libexecdir}/browser/node_modules/old-dependency/index.js"
    printf 'old-web\n' >"${install_datadir}/web/index.html"
    printf 'stale-web\n' >"${install_datadir}/web/stale.js"
    printf 'prefix-sibling\n' >"${prefix}/keep.txt"
    printf 'launch-agent\n' >"${fake_home}/Library/LaunchAgents/keep.plist"
    printf 'index-state\n' >"${video_library}/.mytube/index.json"
    printf 'user-state\n' >"${video_library}/.mytube/user-state.json"
    printf 'thumbnail\n' >"${video_library}/.mytube/thumbnails/keep"

    cp -p "${install_bindir}/pp" "${existing_snapshot}/pp"
    cp -p "${install_bindir}/mytube" "${existing_snapshot}/mytube"
    cp -p "${install_bindir}/mytube.runtime.json" "${existing_snapshot}/mytube.runtime.json"
    cp -p "${install_libexecdir}/video-translator" "${existing_snapshot}/video-translator"
    cp -R "${install_libexecdir}/translator" "${existing_snapshot}/translator"
    cp -R "${install_libexecdir}/browser" "${existing_snapshot}/browser"
    cp -R "${install_datadir}/web" "${existing_snapshot}/web"
}

run_install() {
    without_workflow_env PATH="${INSTALL_TEST_PATH:-${PATH}}" HOME="${fake_home}" \
        MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" PREFIX="${prefix}" \
        BINDIR="${install_bindir}" LIBEXECDIR="${install_libexecdir}" \
        DATADIR="${install_datadir}" JOBS=2 \
        INSTALL_TEST_BACKUP_CAPTURE="${case_root}/backup-path.txt" \
        INSTALL_TEST_MV_LOG="${case_root}/mv.log" \
        "${install_script}" >"${output}" 2>&1
}

run_install_with_relative_prefix() {
    (
        cd "${install_invocation_cwd}"
        without_workflow_env PATH="${INSTALL_TEST_PATH:-${PATH}}" HOME="${fake_home}" \
            MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" \
            PREFIX="${relative_prefix_override}" JOBS=2 \
            INSTALL_TEST_BACKUP_CAPTURE="${case_root}/backup-path.txt" \
            INSTALL_TEST_MV_LOG="${case_root}/mv.log" \
            "${install_script}" >"${output}" 2>&1
    )
}

run_install_with_relative_directories() {
    (
        cd "${install_invocation_cwd}"
        without_workflow_env PATH="${INSTALL_TEST_PATH:-${PATH}}" HOME="${fake_home}" \
            MYTUBE_REPO_ROOT="${fixture}" BUILD_DIR="${build_dir}" \
            PREFIX="${relative_prefix_override}" BINDIR="${relative_bindir_override}" \
            LIBEXECDIR="${relative_libexecdir_override}" \
            DATADIR="${relative_datadir_override}" JOBS=2 \
            INSTALL_TEST_BACKUP_CAPTURE="${case_root}/backup-path.txt" \
            INSTALL_TEST_MV_LOG="${case_root}/mv.log" \
            "${install_script}" >"${output}" 2>&1
    )
}

assert_existing_install_unchanged() {
    assert_expected_file "${existing_snapshot}/pp" "${install_bindir}/pp" Player 755
    assert_expected_file "${existing_snapshot}/mytube" "${install_bindir}/mytube" CLI 755
    assert_expected_file "${existing_snapshot}/mytube.runtime.json" \
        "${install_bindir}/mytube.runtime.json" 'runtime manifest' 644
    assert_expected_file "${existing_snapshot}/video-translator" \
        "${install_libexecdir}/video-translator" Translator 755
    assert_expected_dir "${existing_snapshot}/translator" \
        "${install_libexecdir}/translator" 'Translator runner'
    assert_expected_dir "${existing_snapshot}/browser" "${install_libexecdir}/browser" \
        'Browser runtime'
    assert_expected_dir "${existing_snapshot}/web" "${install_datadir}/web" \
        'web distribution'
    assert_file_content "${prefix}/keep.txt" prefix-sibling
    assert_file_content "${fake_home}/Library/LaunchAgents/keep.plist" launch-agent
    assert_file_content "${video_library}/.mytube/index.json" index-state
    assert_file_content "${video_library}/.mytube/user-state.json" user-state
    assert_file_content "${video_library}/.mytube/thumbnails/keep" thumbnail
}

assert_expected_file() {
    local snapshot="$1" target="$2" label="$3" mode="$4"
    if [[ -e "${snapshot}" ]]; then
        cmp -s "${snapshot}" "${target}" || fail "${label} was not restored byte-for-byte"
        assert_equals "${mode}" "$(file_mode "${target}")" "restored ${label} mode"
    else
        assert_absent "${target}"
    fi
}

assert_expected_dir() {
    local snapshot="$1" target="$2" label="$3"
    if [[ -e "${snapshot}" ]]; then
        diff -r "${snapshot}" "${target}" >/dev/null ||
            fail "${label} was not restored byte-for-byte"
    else
        assert_absent "${target}"
    fi
}

remove_all_existing_targets() {
    case "${install_bindir}:${install_libexecdir}:${install_datadir}:${existing_snapshot}" in
        "${case_root}"/*:"${case_root}"/*:"${case_root}"/*:"${case_root}"/*) ;;
        *) fail 'refusing to remove fixture targets outside the current test case' ;;
    esac
    rm -rf -- \
        "${install_bindir}/pp" \
        "${install_bindir}/mytube" \
        "${install_bindir}/mytube.runtime.json" \
        "${install_libexecdir}/video-translator" \
        "${install_libexecdir}/translator" \
        "${install_libexecdir}/browser" \
        "${install_datadir}/web" \
        "${existing_snapshot}/pp" \
        "${existing_snapshot}/mytube" \
        "${existing_snapshot}/mytube.runtime.json" \
        "${existing_snapshot}/video-translator" \
        "${existing_snapshot}/translator" \
        "${existing_snapshot}/browser" \
        "${existing_snapshot}/web"
}

assert_runtime_manifest() {
    node -e '
const fs = require("node:fs");
const [manifestPath, browserEntrypoint, browserDist, player, translator, translatorRunner] = process.argv.slice(1);
const actual = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
const expected = { schemaVersion: 2, browserEntrypoint, browserDist, player, translator, translatorRunner };
if (JSON.stringify(actual) !== JSON.stringify(expected)) {
  console.error(`manifest mismatch\nactual: ${JSON.stringify(actual)}\nexpected: ${JSON.stringify(expected)}`);
  process.exit(1);
}
' "${install_bindir}/mytube.runtime.json" \
        "${install_libexecdir}/browser/src/server/server.mjs" \
        "${install_datadir}/web" "${install_bindir}/pp" \
        "${install_libexecdir}/video-translator" \
        "${install_libexecdir}/translator/run.sh"
}

assert_successful_install() {
    assert_executable "${install_bindir}/pp"
    assert_executable "${install_bindir}/mytube"
    assert_file "${install_bindir}/mytube.runtime.json"
    assert_executable "${install_libexecdir}/video-translator"
    assert_executable "${install_libexecdir}/translator/run.sh"
    assert_file "${install_libexecdir}/translator/lib-terminal-ui.sh"
    assert_file "${install_libexecdir}/translator/lib-endpoint-broker.sh"
    assert_file "${install_libexecdir}/browser/package.json"
    assert_file_content "${install_libexecdir}/browser/LICENSE" 'fixture license'
    assert_file "${install_libexecdir}/browser/src/server/server.mjs"
    assert_dir "${install_libexecdir}/browser/node_modules/express"
    assert_absent "${install_libexecdir}/browser/node_modules/vite"
    assert_file "${install_datadir}/web/index.html"
    assert_equals 755 "$(file_mode "${install_bindir}/pp")" 'pp mode'
    assert_equals 755 "$(file_mode "${install_bindir}/mytube")" 'mytube mode'
    assert_equals 644 "$(file_mode "${install_bindir}/mytube.runtime.json")" 'manifest mode'
    assert_equals 755 "$(file_mode "${install_libexecdir}/video-translator")" \
        'translator mode'
    assert_equals 755 "$(file_mode "${install_libexecdir}/translator/run.sh")" \
        'Translator runner mode'
    assert_equals 644 \
        "$(file_mode "${install_libexecdir}/translator/lib-terminal-ui.sh")" \
        'Translator terminal helper mode'
    assert_equals 644 \
        "$(file_mode "${install_libexecdir}/translator/lib-endpoint-broker.sh")" \
        'Translator endpoint broker helper mode'
    assert_file_content "${install_libexecdir}/translator/run.sh" \
        '#!/usr/bin/env bash
printf "new-runner\n"'
    assert_file_content "${install_libexecdir}/translator/lib-terminal-ui.sh" \
        'new-terminal-helper'
    assert_file_content "${install_libexecdir}/translator/lib-endpoint-broker.sh" \
        'new-endpoint-broker-helper'
    assert_runtime_manifest
    assert_equals 7 "$(grep -c '^Installed ' "${output}")" 'installed path count'
    assert_contains "${output}" "Installed ${install_bindir}/pp"
    assert_contains "${output}" "Installed ${install_bindir}/mytube"
    assert_contains "${output}" "Installed ${install_bindir}/mytube.runtime.json"
    assert_contains "${output}" "Installed ${install_libexecdir}/video-translator"
    assert_contains "${output}" "Installed ${install_libexecdir}/translator"
    assert_contains "${output}" "Installed ${install_libexecdir}/browser"
    assert_contains "${output}" "Installed ${install_datadir}/web"
    assert_file_content "${prefix}/keep.txt" prefix-sibling
    assert_file_content "${fake_home}/Library/LaunchAgents/keep.plist" launch-agent
    assert_file_content "${video_library}/.mytube/index.json" index-state
    assert_file_content "${video_library}/.mytube/user-state.json" user-state
    assert_file_content "${video_library}/.mytube/thumbnails/keep" thumbnail
}

assert_no_transaction_residue() {
    local residue
    residue="$(find "${install_bindir}" "${install_libexecdir}" "${install_datadir}" \
        \( -name '.*-stage.*' -o -name '.*-backup.*' \) -print -quit)"
    [[ -z "${residue}" ]] || fail "transaction residue remains: ${residue}"
}

assert_reverse_restore_log() {
    assert_file_content "${case_root}/mv.log" 'restore-web
restore-browser
restore-translator-runner
restore-translator
restore-manifest
restore-mytube
restore-player'
}

write_rollback_mv_override() {
    local signal_name="${1:-}"
    override_bin="${case_root}/override-bin"
    : >"${case_root}/mv.log"
    write_executable "${override_bin}/mv" \
        '#!/usr/bin/env bash' \
        'case "${1:-}" in' \
        '  *.web-backup.*) printf "restore-web\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.browser-backup.*) printf "restore-browser\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.translator-runner-backup.*) printf "restore-translator-runner\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.translator-backup.*) printf "restore-translator\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.mytube-runtime-manifest-backup.*) printf "restore-manifest\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.mytube-backup.*) printf "restore-mytube\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        '  *.pp-backup.*) printf "restore-player\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
        'esac' \
        'if [[ -n "${INSTALL_TEST_SIGNAL:-}" && "${1:-}" == *.browser-stage.* && "${2:-}" == "${LIBEXECDIR}/browser" ]]; then' \
        '  /bin/mv "$@"' \
        '  kill -"${INSTALL_TEST_SIGNAL}" "$PPID"' \
        '  exit 0' \
        'fi' \
        'if [[ -z "${INSTALL_TEST_SIGNAL:-}" && "${1:-}" == *.mytube-stage.* && "${2:-}" == "${BINDIR}/mytube" ]]; then exit 42; fi' \
        'exec /bin/mv "$@"'
    INSTALL_TEST_PATH="${override_bin}:${PATH}"
    if [[ -n "${signal_name}" ]]; then
        export INSTALL_TEST_SIGNAL="${signal_name}"
    else
        unset INSTALL_TEST_SIGNAL
    fi
}

write_finalize_rm_override() {
    local mode="$1" signal_name="${2:-}"
    override_bin="${case_root}/override-bin"
    export INSTALL_TEST_FINALIZE_MODE="${mode}"
    export INSTALL_TEST_FINALIZE_SIGNAL="${signal_name}"
    export INSTALL_TEST_FINALIZE_MARKER="${case_root}/finalize-marker"
    write_executable "${override_bin}/rm" \
        '#!/usr/bin/env bash' \
        'backup_arg=""' \
        'for argument in "$@"; do case "${argument}" in *-backup.*) backup_arg="${argument}" ;; esac; done' \
        'if [[ -n "${backup_arg}" && ! -e "${INSTALL_TEST_FINALIZE_MARKER:?}" ]]; then' \
        '  /bin/rm "$@"' \
        '  : >"${INSTALL_TEST_FINALIZE_MARKER}"' \
        '  if [[ "${INSTALL_TEST_FINALIZE_MODE:?}" == error ]]; then exit 47; fi' \
        '  kill -"${INSTALL_TEST_FINALIZE_SIGNAL:?}" "$PPID"' \
        '  exit 0' \
        'fi' \
        'exec /bin/rm "$@"'
    INSTALL_TEST_PATH="${override_bin}:${PATH}"
}

new_case successful-and-idempotent
seed_existing_install
run_install
assert_successful_install
assert_file_content "${install_bindir}/mytube" '#!/usr/bin/env bash
printf "new-mytube\n"'
assert_file_content "${install_libexecdir}/browser/src/server/server.mjs" \
    'export default "new-browser";'
assert_file_content "${install_datadir}/web/index.html" new-web
assert_file_content "${install_datadir}/web/assets/app.js" new-asset
assert_absent "${install_libexecdir}/browser/node_modules/old-dependency"
assert_absent "${install_datadir}/web/stale.js"
assert_no_transaction_residue

printf 'newer-web\n' >"${build_dir}/web/index.html"
printf 'obsolete\n' >"${install_datadir}/web/obsolete.js"
run_install
assert_successful_install
assert_file_content "${install_datadir}/web/index.html" newer-web
assert_absent "${install_datadir}/web/obsolete.js"
assert_file_content "${prefix}/keep.txt" prefix-sibling
assert_file_content "${fake_home}/Library/LaunchAgents/keep.plist" launch-agent
assert_file_content "${video_library}/.mytube/index.json" index-state
assert_file_content "${video_library}/.mytube/user-state.json" user-state
assert_file_content "${video_library}/.mytube/thumbnails/keep" thumbnail
assert_no_transaction_residue

new_case custom-install-directories-with-spaces
install_bindir="${case_root}/custom bin directory"
install_libexecdir="${case_root}/custom libexec directory/mytube"
install_datadir="${case_root}/custom data directory/mytube"
seed_existing_install
run_install
assert_successful_install
assert_no_transaction_residue

new_case relative-prefix-from-installer-invocation-directory
install_invocation_cwd="${case_root}/installer invocation cwd"
relative_prefix_override='relative install prefix'
prefix="${install_invocation_cwd}/${relative_prefix_override}"
install_bindir="${prefix}/bin"
install_libexecdir="${prefix}/libexec/mytube"
install_datadir="${prefix}/share/mytube"
mkdir -p "${install_invocation_cwd}"
seed_existing_install
if ! run_install_with_relative_prefix; then
    fail 'relative PREFIX install should succeed from the invocation directory'
fi
assert_successful_install
assert_no_transaction_residue

new_case relative-prefix-validates-sources-before-creating-destination
install_invocation_cwd="${case_root}/installer invocation cwd"
relative_prefix_override='relative missing-source prefix'
prefix="${install_invocation_cwd}/${relative_prefix_override}"
install_bindir="${prefix}/bin"
install_libexecdir="${prefix}/libexec/mytube"
install_datadir="${prefix}/share/mytube"
mkdir -p "${install_invocation_cwd}"
rm "${build_dir}/bin/mytube"
if run_install_with_relative_prefix; then
    fail 'relative-prefix install should fail when a source artifact is missing'
fi
assert_contains "${output}" 'run make build'
assert_absent "${prefix}"

new_case independently-relative-install-directories-rollback-and-success
install_invocation_cwd="${case_root}/installer invocation cwd"
relative_prefix_override='relative prefix sentinel'
relative_bindir_override='relative custom bin'
relative_libexecdir_override='relative custom libexec/mytube'
relative_datadir_override='relative custom data/mytube'
prefix="${install_invocation_cwd}/${relative_prefix_override}"
install_bindir="${install_invocation_cwd}/${relative_bindir_override}"
install_libexecdir="${install_invocation_cwd}/${relative_libexecdir_override}"
install_datadir="${install_invocation_cwd}/${relative_datadir_override}"
mkdir -p "${install_invocation_cwd}"
seed_existing_install
write_rollback_mv_override
if run_install_with_relative_directories; then
    fail 'relative-directory replacement failure should roll back'
fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_reverse_restore_log
assert_no_transaction_residue
if ! run_install_with_relative_directories; then
    fail 'independently relative install directories should succeed from the invocation directory'
fi
assert_successful_install
assert_no_transaction_residue

for missing in player mytube translator translator-runner translator-broker browser-runtime web; do
    new_case "missing-${missing}"
    seed_existing_install
    case "${missing}" in
        player) rm "${build_dir}/bin/pp" ;;
        mytube) rm "${build_dir}/bin/mytube" ;;
        translator) rm "${build_dir}/translator/video-translator" ;;
        translator-runner) rm "${build_dir}/translator-runner/run.sh" ;;
        translator-broker) rm "${build_dir}/translator-runner/lib-endpoint-broker.sh" ;;
        browser-runtime) rm -rf -- "${build_dir}/browser-runtime" ;;
        web) rm "${build_dir}/web/index.html" ;;
    esac
    if run_install; then fail "missing ${missing} artifact should fail"; fi
    assert_contains "${output}" 'run make build'
    assert_existing_install_unchanged
    assert_no_transaction_residue
done

new_case browser-runtime-staging-failure
seed_existing_install
override_bin="${case_root}/override-bin"
write_executable "${override_bin}/cp" \
    '#!/usr/bin/env bash' \
    'if [[ "${2:-}" == */browser-runtime/. ]]; then exit 41; fi' \
    'exec /bin/cp "$@"'
INSTALL_TEST_PATH="${override_bin}:${PATH}"
if run_install; then fail 'Browser runtime staging failure should fail'; fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_no_transaction_residue

new_case manifest-generation-failure
seed_existing_install
override_bin="${case_root}/override-bin"
write_executable "${override_bin}/node" '#!/usr/bin/env bash' 'exit 43'
INSTALL_TEST_PATH="${override_bin}:${PATH}"
if run_install; then fail 'manifest generation failure should fail'; fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_no_transaction_residue

new_case pre-existing-backup-rejected-before-staging
seed_existing_install
override_bin="${case_root}/override-bin"
write_executable "${override_bin}/mkdir" \
    '#!/usr/bin/env bash' \
    '/bin/mkdir "$@"' \
    'backup="${BINDIR}/.pp-backup.${PPID}"' \
    'printf "preexisting-backup\n" >"${backup}"' \
    'printf "%s\n" "${backup}" >"${INSTALL_TEST_BACKUP_CAPTURE:?}"'
INSTALL_TEST_PATH="${override_bin}:${PATH}"
if run_install; then fail 'pre-existing backup path should be rejected'; fi
unset INSTALL_TEST_PATH
assert_contains "${output}" 'backup path already exists'
assert_existing_install_unchanged
backup_path="$(cat "${case_root}/backup-path.txt")"
assert_file_content "${backup_path}" preexisting-backup

new_case replacement-failure-after-cli-backup
seed_existing_install
write_rollback_mv_override
if run_install; then fail 'failed CLI replacement should roll back'; fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_reverse_restore_log
assert_no_transaction_residue

for install_signal in HUP INT TERM; do
    new_case "signal-${install_signal}-after-browser-runtime-replacement"
    seed_existing_install
    write_rollback_mv_override "${install_signal}"
    if run_install; then
        fail "${install_signal} after Browser runtime replacement should abort and roll back"
    fi
    unset INSTALL_TEST_PATH INSTALL_TEST_SIGNAL
    assert_existing_install_unchanged
    assert_reverse_restore_log
    assert_no_transaction_residue
done

new_case absent-originals-removed-on-rollback
seed_existing_install
remove_all_existing_targets
write_rollback_mv_override
if run_install; then fail 'replacement failure with absent originals should fail'; fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_no_transaction_residue

new_case backup-loop-failure
seed_existing_install
override_bin="${case_root}/override-bin"
write_executable "${override_bin}/mv" \
    '#!/usr/bin/env bash' \
    'if [[ "${1:-}" == "${LIBEXECDIR}/video-translator" && "${2:-}" == *.translator-backup.* ]]; then exit 44; fi' \
    'exec /bin/mv "$@"'
INSTALL_TEST_PATH="${override_bin}:${PATH}"
if run_install; then fail 'backup-loop failure should fail'; fi
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_no_transaction_residue

new_case signal-during-rollback-cleanup
seed_existing_install
override_bin="${case_root}/override-bin"
: >"${case_root}/mv.log"
write_executable "${override_bin}/mv" \
    '#!/usr/bin/env bash' \
    'case "${1:-}" in' \
    '  *.web-backup.*)' \
    '    printf "restore-web\n" >>"${INSTALL_TEST_MV_LOG:?}"' \
    '    /bin/mv "$@"' \
    '    kill -TERM "$PPID"' \
    '    exit 0' \
    '    ;;' \
    '  *.browser-backup.*) printf "restore-browser\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    '  *.translator-runner-backup.*) printf "restore-translator-runner\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    '  *.translator-backup.*) printf "restore-translator\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    '  *.mytube-runtime-manifest-backup.*) printf "restore-manifest\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    '  *.mytube-backup.*) printf "restore-mytube\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    '  *.pp-backup.*) printf "restore-player\n" >>"${INSTALL_TEST_MV_LOG:?}" ;;' \
    'esac' \
    'if [[ "${1:-}" == *.mytube-stage.* && "${2:-}" == "${BINDIR}/mytube" ]]; then exit 42; fi' \
    'exec /bin/mv "$@"'
INSTALL_TEST_PATH="${override_bin}:${PATH}"
install_status=0
run_install || install_status=$?
assert_equals 42 "${install_status}" 'replacement status after rollback cleanup signal'
unset INSTALL_TEST_PATH
assert_existing_install_unchanged
assert_reverse_restore_log
assert_no_transaction_residue

new_case second-signal-at-cleanup-entry
seed_existing_install
write_rollback_mv_override
cleanup_entry_probe="${case_root}/cleanup-entry-probe.sh"
write_executable "${cleanup_entry_probe}" \
    '#!/usr/bin/env bash' \
    'set -T' \
    "trap 'if [[ \"\$0\" == \"\${INSTALL_TEST_INSTALL_SCRIPT:-}\" && \"\${FUNCNAME[0]:-}\" == cleanup_install && \"\${BASH_COMMAND}\" == local\\ exit_status=* && \"\${INSTALL_TEST_ENTRY_SIGNAL_SENT:-0}\" -eq 0 ]]; then INSTALL_TEST_ENTRY_SIGNAL_SENT=1; trap - DEBUG; : >\"\${INSTALL_TEST_ENTRY_SIGNAL_MARKER:?}\"; kill -TERM \"\$\$\"; fi' DEBUG"
export BASH_ENV="${cleanup_entry_probe}"
export INSTALL_TEST_INSTALL_SCRIPT="${install_script}"
export INSTALL_TEST_ENTRY_SIGNAL_MARKER="${case_root}/cleanup-entry-signal-marker"
install_status=0
run_install || install_status=$?
assert_file "${INSTALL_TEST_ENTRY_SIGNAL_MARKER}"
unset BASH_ENV INSTALL_TEST_INSTALL_SCRIPT INSTALL_TEST_ENTRY_SIGNAL_MARKER \
    INSTALL_TEST_PATH
assert_equals 42 "${install_status}" 'replacement status after cleanup-entry signal'
assert_existing_install_unchanged
assert_reverse_restore_log
assert_no_transaction_residue

new_case signal-during-stage-cleanup
seed_existing_install
override_bin="${case_root}/override-bin"
write_executable "${override_bin}/node" '#!/usr/bin/env bash' 'exit 43'
write_executable "${override_bin}/rm" \
    '#!/usr/bin/env bash' \
    'stage_arg=""' \
    'for argument in "$@"; do case "${argument}" in *-stage.*) stage_arg="${argument}" ;; esac; done' \
    'if [[ -n "${stage_arg}" && ! -e "${INSTALL_TEST_STAGE_CLEANUP_MARKER:?}" ]]; then' \
    '  /bin/rm "$@"' \
    '  : >"${INSTALL_TEST_STAGE_CLEANUP_MARKER}"' \
    '  kill -TERM "$PPID"' \
    '  exit 0' \
    'fi' \
    'exec /bin/rm "$@"'
export INSTALL_TEST_STAGE_CLEANUP_MARKER="${case_root}/stage-cleanup-marker"
INSTALL_TEST_PATH="${override_bin}:${PATH}"
install_status=0
run_install || install_status=$?
assert_equals 43 "${install_status}" 'manifest status after stage cleanup signal'
unset INSTALL_TEST_PATH INSTALL_TEST_STAGE_CLEANUP_MARKER
assert_existing_install_unchanged
assert_no_transaction_residue

new_case backup-removal-error-after-commit
seed_existing_install
write_finalize_rm_override error
if ! run_install; then fail 'backup-removal status must not turn a committed install into failure'; fi
unset INSTALL_TEST_PATH INSTALL_TEST_FINALIZE_MODE INSTALL_TEST_FINALIZE_SIGNAL \
    INSTALL_TEST_FINALIZE_MARKER
assert_successful_install
assert_no_transaction_residue

for finalize_signal in HUP INT TERM; do
    new_case "signal-${finalize_signal}-during-backup-finalization"
    seed_existing_install
    write_finalize_rm_override signal "${finalize_signal}"
    if ! run_install; then
        fail "${finalize_signal} during backup finalization must not turn commit into failure"
    fi
    unset INSTALL_TEST_PATH INSTALL_TEST_FINALIZE_MODE INSTALL_TEST_FINALIZE_SIGNAL \
        INSTALL_TEST_FINALIZE_MARKER
    assert_successful_install
    assert_no_transaction_residue
done

printf 'PASS: seven-target transactional install\n'
