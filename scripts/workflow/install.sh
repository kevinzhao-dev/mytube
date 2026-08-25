#!/usr/bin/env bash
set -euo pipefail

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

player_source="${BUILD_DIR}/bin/pp"
mytube_source="${BUILD_DIR}/bin/mytube"
translator_source="${BUILD_DIR}/translator/video-translator"
translator_runner_source="${BUILD_DIR}/translator-runner"
browser_source="${BUILD_DIR}/browser-runtime"
web_source="${BUILD_DIR}/web"

[[ -x "${player_source}" ]] || workflow_fail "missing ${player_source}; run make build"
[[ -x "${mytube_source}" ]] || workflow_fail "missing ${mytube_source}; run make build"
[[ -x "${translator_source}" ]] || workflow_fail "missing ${translator_source}; run make build"
[[ -x "${translator_runner_source}/run.sh" ]] ||
    workflow_fail "missing ${translator_runner_source}/run.sh; run make build"
[[ -f "${translator_runner_source}/lib-terminal-ui.sh" ]] ||
    workflow_fail "missing ${translator_runner_source}/lib-terminal-ui.sh; run make build"
[[ -f "${translator_runner_source}/lib-endpoint-broker.sh" ]] ||
    workflow_fail "missing ${translator_runner_source}/lib-endpoint-broker.sh; run make build"
[[ -f "${browser_source}/package.json" ]] ||
    workflow_fail "missing ${browser_source}/package.json; run make build"
[[ -f "${browser_source}/LICENSE" ]] ||
    workflow_fail "missing ${browser_source}/LICENSE; run make build"
[[ -f "${browser_source}/src/server/server.mjs" ]] ||
    workflow_fail "missing ${browser_source}/src/server/server.mjs; run make build"
[[ -d "${browser_source}/node_modules/express" ]] ||
    workflow_fail "missing ${browser_source}/node_modules/express; run make build"
[[ ! -d "${browser_source}/node_modules/vite" ]] ||
    workflow_fail "unexpected ${browser_source}/node_modules/vite; run make build"
[[ -f "${web_source}/index.html" ]] ||
    workflow_fail "missing ${web_source}/index.html; run make build"

install_invocation_cwd="$(pwd -P)"
normalize_install_path() {
    local input="$1" absolute component result=''
    local components=() normalized=()
    case "${input}" in
        /*) absolute="${input}" ;;
        *) absolute="${install_invocation_cwd}/${input}" ;;
    esac
    local IFS='/'
    read -r -a components <<<"${absolute}"
    for component in "${components[@]}"; do
        case "${component}" in
            ''|.) ;;
            ..)
                if [[ ${#normalized[@]} -gt 0 ]]; then
                    unset 'normalized[${#normalized[@]}-1]'
                fi
                ;;
            *) normalized[${#normalized[@]}]="${component}" ;;
        esac
    done
    for component in "${normalized[@]}"; do
        result="${result}/${component}"
    done
    printf '%s\n' "${result:-/}"
}

PREFIX="$(normalize_install_path "${PREFIX}")"
BINDIR="$(normalize_install_path "${BINDIR}")"
LIBEXECDIR="$(normalize_install_path "${LIBEXECDIR}")"
DATADIR="$(normalize_install_path "${DATADIR}")"

mkdir -p "${BINDIR}" "${LIBEXECDIR}" "${DATADIR}"

# Resolve any destination-directory symlinks before targets, stages, backups,
# and the runtime manifest are named.
BINDIR="$(cd -P "${BINDIR}" && pwd)"
LIBEXECDIR="$(cd -P "${LIBEXECDIR}" && pwd)"
DATADIR="$(cd -P "${DATADIR}" && pwd)"
if [[ -d "${PREFIX}" ]]; then
    PREFIX="$(cd -P "${PREFIX}" && pwd)"
fi
export PREFIX BINDIR LIBEXECDIR DATADIR

player_target="${BINDIR}/pp"
mytube_target="${BINDIR}/mytube"
manifest_target="${BINDIR}/mytube.runtime.json"
translator_target="${LIBEXECDIR}/video-translator"
translator_runner_target="${LIBEXECDIR}/translator"
browser_target="${LIBEXECDIR}/browser"
web_target="${DATADIR}/web"

targets=(
    "${player_target}"
    "${mytube_target}"
    "${manifest_target}"
    "${translator_target}"
    "${translator_runner_target}"
    "${browser_target}"
    "${web_target}"
)
stages=('' '' '' '' '' '' '')
backups=(
    "${BINDIR}/.pp-backup.$$"
    "${BINDIR}/.mytube-backup.$$"
    "${BINDIR}/.mytube-runtime-manifest-backup.$$"
    "${LIBEXECDIR}/.translator-backup.$$"
    "${LIBEXECDIR}/.translator-runner-backup.$$"
    "${LIBEXECDIR}/.browser-backup.$$"
    "${DATADIR}/.web-backup.$$"
)
originals=(0 0 0 0 0 0 0)
target_count=${#targets[@]}
transaction_active=0
cleanup_started=0
cleanup_status=0

path_exists() {
    [[ -e "$1" || -L "$1" ]]
}

for ((index = 0; index < target_count; index++)); do
    if path_exists "${backups[index]}"; then
        workflow_fail "backup path already exists: ${backups[index]}"
    fi
done

rollback_item() {
    local original="$1" target="$2" backup="$3" stage="$4"
    if [[ "${original}" -eq 1 ]]; then
        if path_exists "${backup}"; then
            if path_exists "${target}"; then
                rm -rf -- "${target}"
            fi
            mv "${backup}" "${target}"
        else
            path_exists "${target}"
        fi
    elif ! path_exists "${stage}" && path_exists "${target}"; then
        rm -rf -- "${target}"
    fi
}

rollback_install() {
    local rollback_status=0 index
    for ((index = target_count - 1; index >= 0; index--)); do
        rollback_item "${originals[index]}" "${targets[index]}" \
            "${backups[index]}" "${stages[index]}" || rollback_status=1
    done
    return "${rollback_status}"
}

cleanup_install() {
    local exit_status="$1" index
    set +e
    if [[ "${transaction_active}" -eq 1 ]]; then
        rollback_install || printf 'mytube workflow: install rollback was incomplete\n' >&2
    fi
    for ((index = 0; index < target_count; index++)); do
        if [[ -n "${stages[index]}" ]] && path_exists "${stages[index]}"; then
            rm -rf -- "${stages[index]}"
        fi
    done
    exit "${exit_status}"
}

begin_cleanup() {
    trap '' HUP INT TERM
    trap - EXIT
    cleanup_install "${cleanup_status}"
}

trap 'cleanup_status=$? cleanup_started=1; begin_cleanup' EXIT
trap 'if (( cleanup_started++ )); then :; else cleanup_status=129; begin_cleanup; fi' HUP
trap 'if (( cleanup_started++ )); then :; else cleanup_status=130; begin_cleanup; fi' INT
trap 'if (( cleanup_started++ )); then :; else cleanup_status=143; begin_cleanup; fi' TERM

stages[0]="$(mktemp "${BINDIR}/.pp-stage.XXXXXX")"
stages[1]="$(mktemp "${BINDIR}/.mytube-stage.XXXXXX")"
stages[2]="$(mktemp "${BINDIR}/.mytube-runtime-manifest-stage.XXXXXX")"
stages[3]="$(mktemp "${LIBEXECDIR}/.translator-stage.XXXXXX")"
stages[4]="$(mktemp -d "${LIBEXECDIR}/.translator-runner-stage.XXXXXX")"
stages[5]="$(mktemp -d "${LIBEXECDIR}/.browser-stage.XXXXXX")"
stages[6]="$(mktemp -d "${DATADIR}/.web-stage.XXXXXX")"

install -m 0755 "${player_source}" "${stages[0]}"
install -m 0755 "${mytube_source}" "${stages[1]}"
node "${REPO_ROOT}/scripts/workflow/write-runtime-manifest.mjs" \
    "${stages[2]}" \
    "${browser_target}/src/server/server.mjs" \
    "${web_target}" \
    "${player_target}" \
    "${translator_target}" \
    "${translator_runner_target}/run.sh"
chmod 0644 "${stages[2]}"
install -m 0755 "${translator_source}" "${stages[3]}"
cp -R "${translator_runner_source}/." "${stages[4]}/"
cp -R "${browser_source}/." "${stages[5]}/"
cp -R "${web_source}/." "${stages[6]}/"

[[ -x "${stages[0]}" ]] || workflow_fail 'staged Player is not executable'
[[ -x "${stages[1]}" ]] || workflow_fail 'staged mytube CLI is not executable'
[[ -f "${stages[2]}" ]] || workflow_fail 'staged runtime manifest is missing'
[[ -x "${stages[3]}" ]] || workflow_fail 'staged Translator is not executable'
[[ -x "${stages[4]}/run.sh" ]] || workflow_fail 'staged Translator runner is not executable'
[[ -f "${stages[4]}/lib-terminal-ui.sh" ]] ||
    workflow_fail 'staged Translator terminal helper is missing'
[[ -f "${stages[4]}/lib-endpoint-broker.sh" ]] ||
    workflow_fail 'staged Translator endpoint broker helper is missing'
[[ -f "${stages[5]}/package.json" ]] ||
    workflow_fail 'staged Browser runtime is missing package.json'
[[ -f "${stages[5]}/LICENSE" ]] ||
    workflow_fail 'staged Browser runtime is missing LICENSE'
[[ -f "${stages[5]}/src/server/server.mjs" ]] ||
    workflow_fail 'staged Browser runtime is missing server.mjs'
[[ -d "${stages[5]}/node_modules/express" ]] ||
    workflow_fail 'staged Browser runtime is missing Express'
[[ ! -d "${stages[5]}/node_modules/vite" ]] ||
    workflow_fail 'staged Browser runtime contains Vite'
[[ -f "${stages[6]}/index.html" ]] || workflow_fail 'staged web distribution is missing index.html'

for ((index = 0; index < target_count; index++)); do
    if path_exists "${targets[index]}"; then
        originals[index]=1
    fi
done

transaction_active=1
for ((index = 0; index < target_count; index++)); do
    if [[ "${originals[index]}" -eq 1 ]]; then
        mv "${targets[index]}" "${backups[index]}"
    fi
done
for ((index = 0; index < target_count; index++)); do
    mv "${stages[index]}" "${targets[index]}"
done

# All seven replacements are complete. From here, finish the commit even if
# backup disposal reports an error or a signal arrives.
trap '' HUP INT TERM
transaction_active=0
trap - EXIT
set +e
backup_cleanup_incomplete=0
for ((index = 0; index < target_count; index++)); do
    if [[ "${originals[index]}" -eq 1 ]]; then
        rm -rf -- "${backups[index]}"
        if path_exists "${backups[index]}"; then
            backup_cleanup_incomplete=1
        fi
    fi
done

if [[ "${backup_cleanup_incomplete}" -eq 1 ]]; then
    printf 'mytube workflow: install committed; old backup cleanup was incomplete\n' >&2
fi
printf 'Installed %s\n' "${targets[@]}"
exit 0
