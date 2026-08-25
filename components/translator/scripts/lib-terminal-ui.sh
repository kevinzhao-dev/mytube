#!/usr/bin/env bash

UI_COLOR=0
UI_RESET=""
UI_BOLD=""
UI_DIM=""
UI_RED=""
UI_GREEN=""
UI_YELLOW=""
UI_BLUE=""
UI_CYAN=""
UI_VERBOSE="${VIDEO_TRANSLATOR_VERBOSE:-0}"
UI_PLAIN="${VIDEO_TRANSLATOR_PLAIN:-0}"

ui_enabled() {
    case "${1:-0}" in
        1|true|TRUE|yes|YES|on|ON)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

ui_init() {
    UI_COLOR=0
    if ui_enabled "${UI_PLAIN}" || [ -n "${NO_COLOR:-}" ] || [ "${TERM:-}" = "dumb" ]; then
        UI_COLOR=0
    elif ui_enabled "${FORCE_COLOR:-0}" || [ -t 1 ]; then
        UI_COLOR=1
    fi

    if [ "${UI_COLOR}" -eq 1 ]; then
        UI_RESET=$'\033[0m'
        UI_BOLD=$'\033[1m'
        UI_DIM=$'\033[2m'
        UI_RED=$'\033[31m'
        UI_GREEN=$'\033[32m'
        UI_YELLOW=$'\033[33m'
        UI_BLUE=$'\033[34m'
        UI_CYAN=$'\033[36m'
    else
        UI_RESET=""
        UI_BOLD=""
        UI_DIM=""
        UI_RED=""
        UI_GREEN=""
        UI_YELLOW=""
        UI_BLUE=""
        UI_CYAN=""
    fi
}

ui_color_for() {
    case "$1" in
        bold) printf '%s' "${UI_BOLD}" ;;
        dim) printf '%s' "${UI_DIM}" ;;
        red) printf '%s' "${UI_RED}" ;;
        green) printf '%s' "${UI_GREEN}" ;;
        yellow) printf '%s' "${UI_YELLOW}" ;;
        blue) printf '%s' "${UI_BLUE}" ;;
        cyan) printf '%s' "${UI_CYAN}" ;;
        *) printf '' ;;
    esac
}

ui_line() {
    local color="$1"
    shift
    printf '%s%s%s\n' "$(ui_color_for "${color}")" "$*" "${UI_RESET}"
}

ui_title() {
    printf '\n'
    ui_line bold "== $* =="
}

ui_section() {
    printf '\n'
    ui_line cyan "$*"
}

ui_info() {
    ui_line blue "INFO  $*"
}

ui_success() {
    ui_line green "OK    $*"
}

ui_warn() {
    ui_line yellow "WARN  $*"
}

ui_error() {
    ui_line red "ERROR $*" >&2
}

ui_kv() {
    local label="$1"
    local value="$2"
    printf '  %-14s %s\n' "${label}" "${value}"
}

ui_path() {
    local path="$1"
    if [ -n "${HOME:-}" ]; then
        case "${path}" in
            "${HOME}")
                printf '~'
                return
                ;;
            "${HOME}"/*)
                printf '~/%s' "${path#"${HOME}/"}"
                return
                ;;
        esac
    fi
    printf '%s' "${path}"
}

ui_basename() {
    basename -- "$1"
}

ui_elapsed() {
    local start="$1"
    local now
    local seconds
    local hours
    local minutes
    local secs

    now="$(date +%s)"
    seconds=$((now - start))
    if [ "${seconds}" -lt 0 ]; then
        seconds=0
    fi

    hours=$((seconds / 3600))
    minutes=$(((seconds % 3600) / 60))
    secs=$((seconds % 60))

    if [ "${hours}" -gt 0 ]; then
        printf '%dh %02dm %02ds' "${hours}" "${minutes}" "${secs}"
    elif [ "${minutes}" -gt 0 ]; then
        printf '%dm %02ds' "${minutes}" "${secs}"
    else
        printf '%ds' "${secs}"
    fi
}

ui_quote_command() {
    local first=1
    local arg
    for arg in "$@"; do
        if [ "${first}" -eq 0 ]; then
            printf ' '
        fi
        first=0
        printf '%q' "${arg}"
    done
}

ui_command_if_verbose() {
    local label="$1"
    shift
    if ui_enabled "${UI_VERBOSE}"; then
        ui_kv "${label}" "$(ui_quote_command "$@")"
    fi
}
