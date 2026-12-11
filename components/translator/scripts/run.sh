#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(CDPATH= cd -- "${SCRIPT_DIR}/.." && pwd)"
. "${SCRIPT_DIR}/lib-terminal-ui.sh"
. "${SCRIPT_DIR}/lib-endpoint-broker.sh"

resolve_runtime_command() {
    local name="$1" resolved
    resolved="$(command -v "${name}" 2>/dev/null || true)"
    printf '%s\n' "${resolved:-${name}}"
}

VIDEO=""
ROOT_DIR=""
POSITIONAL_INPUT=""
PIPELINE_SCRIPT="${PIPELINE_SCRIPT:-${SCRIPT_DIR}/run.sh}"
WORKSPACE_ROOT="${VIDEO_TRANSLATOR_WORKSPACE_ROOT:-${HOME}/translate-output}"
if [ -n "${VIDEO_TRANSLATOR_BIN:-}" ]; then
    VIDEO_TRANSLATOR_BIN="${VIDEO_TRANSLATOR_BIN}"
elif [ -x "${SCRIPT_DIR}/../video-translator" ]; then
    VIDEO_TRANSLATOR_BIN="${SCRIPT_DIR}/../video-translator"
else
    VIDEO_TRANSLATOR_BIN="${REPO_ROOT}/build/video-translator"
fi
MYTUBE_DATA_DIR="${XDG_DATA_HOME:-${HOME}/.local/share}/mytube"
FFMPEG="${FFMPEG:-$(resolve_runtime_command ffmpeg)}"
CURL="${CURL:-$(resolve_runtime_command curl)}"
HEALTH_CONNECT_TIMEOUT_SECONDS="${VIDEO_TRANSLATOR_CURL_CONNECT_TIMEOUT_SECONDS:-1}"
HEALTH_MAX_TIME_SECONDS="${VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS:-3}"
LLAMA_READY_TIMEOUT_SECONDS="${VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS:-180}"
OWNED_PROCESS_TERM_GRACE_SECONDS="${VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS:-3}"
OWNED_PROCESS_KILL_WAIT_SECONDS="${VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS:-1}"
QUEUE_RELEASE_TIMEOUT_SECONDS="${VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS:-2}"
QUEUE_RELEASE_TERM_GRACE_SECONDS="${VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS:-1}"
QUEUE_WORKER_TERM_GRACE_SECONDS="${VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS:-5}"
QUEUE_WORKER_KILL_WAIT_SECONDS="${VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS:-1}"
RUNNER_OUTER_GRACE_SECONDS="${VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS:-16}"
RUNNER_SHUTDOWN_MARGIN_SECONDS=1
WATCHDOG_CANCEL_TERM_GRACE_SECONDS=0.1
WATCHDOG_CANCEL_KILL_WAIT_SECONDS=0.2
QUEUE_DRAIN_CLEANUP_FAILURE_STATUS=70
WHISPER_CLI="${WHISPER_CLI:-$(resolve_runtime_command whisper-cli)}"
WHISPER_MODEL="${WHISPER_MODEL:-${MYTUBE_DATA_DIR}/models/ggml-large-v3-turbo.bin}"
ASR_BACKEND="${ASR_BACKEND:-whispercpp}"
LLAMA_SERVER="${LLAMA_SERVER:-$(resolve_runtime_command llama-server)}"
LLAMA_MODEL="${LLAMA_MODEL:-${MYTUBE_DATA_DIR}/models/Qwen3.8-27B-UD-Q5_K_M.gguf}"
LLAMA_HOST="${LLAMA_HOST:-127.0.0.1}"
LLAMA_PORT="${LLAMA_PORT:-18080}"
TRANSLATOR_MODEL="${TRANSLATOR_MODEL:-qwen3.8-27b-local}"
TRANSLATOR_ENDPOINT_POLICY="${TRANSLATOR_ENDPOINT_POLICY:-}"
TRANSLATOR_ENDPOINTS="${TRANSLATOR_ENDPOINTS:-local}"
LLAMA_CONTEXT="${LLAMA_CONTEXT:-4096}"
LLAMA_N_GPU_LAYERS="${LLAMA_N_GPU_LAYERS:-all}"
SHOW_PERFORMANCE_SCRIPT="${SHOW_PERFORMANCE_SCRIPT:-}"
START_SERVER=1
KEEP_SERVER=0
DRY_RUN=0
SCAN_ONLY=0
STOP_ON_ERROR=0
INTERACTIVE=1
QUEUE_SUBMIT=0
QUEUE_POLICY="${QUEUE_POLICY:-never}"
QUEUE_MODE="${QUEUE_MODE:-stage}"
QUEUE_WORKER_ACTIVE_WITHIN_MS="${QUEUE_WORKER_ACTIVE_WITHIN_MS:-30000}"
QUEUE_DECISION="direct"
SHOW_PERFORMANCE=0
RESUME_FLAG=""
RETRANSLATE=0
EXPORT_JA_SRT=0
KEEP_WORKSPACE_AUDIO=0
CONTAINMENT_OPTION_SET=0
CONTAINMENT_POLICY=""
LOGICAL_INPUT_PATH=""
PERMITTED_LIBRARY_ROOT=""
PERMITTED_LIBRARY_ROOT_DEVICE=""
PERMITTED_LIBRARY_ROOT_INODE=""
INPUT_DEVICE=""
INPUT_INODE=""
SERVER_PID=""
SERVER_PGID=""
SERVER_PID_FILE=""
SERVER_OWNERSHIP_TOKEN="${VIDEO_TRANSLATOR_SERVER_OWNERSHIP_TOKEN:-}"
SERVER_STARTED=0
SERVER_LOG=""
TOTAL_MP4=0
SKIPPED_SRT=0
SKIPPED_MISSING=0
SKIPPED_NO_AUDIO=0
PENDING_VIDEOS=()
LLAMA_CMD=()
PIPELINE_CMD=()
PIPELINE_COMMAND=()
BATCH_SERVER_PID_FILE=""
BATCH_SERVER_OWNERSHIP_TOKEN=""
BATCH_STARTED_SERVER=0
SPECIAL_MODE=""
DRAIN_WORKER_PID=""
DRAIN_WORKER_PGID=""
DRAIN_WORKER_ID=""
DRAIN_WORKER_LAUNCHED=0
DRAIN_CLEANED=0
DRAIN_ENDPOINT_ACTION=""
DRAIN_ENDPOINT_BASE_URL=""
JSON_EVENTS=0
READINESS_PROBE_PID=""
READINESS_PROBE_PGID=""
READINESS_DEADLINE_PID=""
READINESS_DEADLINE_PGID=""
PREFLIGHT_ERROR_NAMES=()
PREFLIGHT_ERROR_PATHS=()
PREFLIGHT_ERROR_MESSAGES=()

usage() {
    cat <<'USAGE'
Usage:
  scripts/run.sh [options] /path/to/video.mp4
  scripts/run.sh [options] /path/to/dir
  scripts/run.sh [options] --video /path/to/video.mp4
  scripts/run.sh [options] --dir /path/to/dir
  scripts/run.sh web [options]
  scripts/run.sh worker [options]
  scripts/run.sh preflight [options]
  scripts/run.sh queue-drain --worker-id ID [options]
  scripts/run.sh performance [options]

Runs the local subtitle pipeline by default. File input runs one video.
Directory input recursively scans MP4 files, skips files with an existing
same-stem .srt, and reuses one llama.cpp server for the pending files.

Subcommands:
  web                         Start the local Web UI.
  worker                      Run a local queue worker.
  preflight                   Validate Translator runtime dependencies.
  queue-drain                 Drain queued whole-video jobs with one worker.
  performance                 Print a terminal performance summary.

Outputs:
  /path/to/video.srt
  /path/to/video.ja.srt only with --export-ja-srt

Options:
  --video PATH                 Input MP4. May also be passed as the final positional argument.
  --dir PATH                   Directory to scan recursively. May also be passed positionally.
  --pipeline-script PATH       Single-file runner used by directory mode. Default: this script.
  --workspace-root PATH        Internal checkpoint/log root. Default: $HOME/translate-output
  --video-translator-bin PATH  video-translator binary. Default: ./build/video-translator
  --ffmpeg PATH                ffmpeg executable. Default: /opt/homebrew/bin/ffmpeg
  --curl PATH                  curl executable. Default: /usr/bin/curl
  --asr NAME                   ASR shortcut: whispercpp or whisper.
  --asr-backend NAME           whispercpp. Default: whispercpp
  --whisper-cli PATH           whisper.cpp CLI executable.
  --whisper-model PATH         whisper.cpp ggml model.
  --llama-server PATH          llama.cpp server executable.
  --llama-model PATH           llama.cpp GGUF model.
  --host HOST                  llama.cpp host. Default: 127.0.0.1
  --port PORT                  llama.cpp port. Default: 18080
  --translator-model NAME      OpenAI-compatible model name / llama.cpp alias. Default: qwen3.8-27b-local
  --context TOKENS             llama.cpp context size. Default: 4096
  --ngl VALUE                  llama.cpp -ngl value. Default: all
  --no-start-server            Require an already-running llama.cpp server.
  --keep-server                Leave a server started by this script running after translation.
  --server-pid-file PATH       Write the started llama.cpp server PID to PATH.
  --queue POLICY               Queue policy: never, always, or auto. Default: never.
  --queue-submit               Submit jobs to the local queue instead of running them now.
  --queue-mode NAME            Queue mode: stage or whole. Default: stage
  --translator-endpoint-policy NAME
                               Queue endpoint policy: pinned or managed.
  --queue-worker-active-within-ms N
                               Auto queue worker heartbeat window. Default: 30000
  --containment-policy NAME    Strict queued path policy. Supported: canonical-v1.
  --logical-input-path PATH    Indexed Web path retained for queue status/UI mapping.
  --permitted-library-root PATH
                               Canonical library root permitted for queued output.
  --permitted-library-root-device N
  --permitted-library-root-inode N
  --input-device N
  --input-inode N              Captured decimal filesystem identities.
  --export-ja-srt              Also export Japanese ASR transcript as video.ja.srt.
  --keep-workspace-audio       Keep audio.wav in completed workspaces.
  --no-resume                  Pass --no-resume to video-translator.
  --retranslate                Recompute and replace existing subtitles after success.
  --stop-on-error              Directory mode: stop after the first failed video.
  --no-interactive             Directory mode: never prompt after a failed video.
  --scan-only                  Directory mode: print counts and pending files without validating runtimes.
  --dry-run                    Validate paths and print commands without running them.
  --verbose                    Print generated llama.cpp and video-translator commands.
  --show-performance           Print performance metrics from job.sqlite after a successful run.
  --show-performance-script PATH
                               Optional external performance summary script.
  --plain                      Disable ANSI colors even when stdout is a terminal.
  -h, --help                   Show this help.

Environment variables with the same names are also supported, for example:
  WHISPER_MODEL=/path/to/ggml-model.bin scripts/run.sh video.mp4
USAGE
}

die() {
    ui_error "$*"
    exit 1
}

set_asr_backend() {
    case "$1" in
        whisper|whispercpp|whisper.cpp)
            ASR_BACKEND="whispercpp"
            ;;
        *)
            die "unknown ASR: $1"
            ;;
    esac
}

worker_usage() {
    cat <<'USAGE'
Usage:
  scripts/run.sh worker [options]

Runs a local queue worker for video-translator jobs.

Options:
  --workspace-root PATH        Queue/artifact root. Default: $HOME/translate-output
  --video-translator-bin PATH  video-translator binary. Default: ./build/video-translator
  --worker-id ID               Worker identifier. Default: worker-$$
  --stages LIST                Comma-separated stages this worker may lease.
                               Default: audio,asr,translate,export
  --poll-ms N                  Poll interval in milliseconds. Default: 1000
  --lease-ms N                 Lease duration in milliseconds. Default: 300000
  --max-attempts N             Max attempts per task. Default: 2
  --once                       Run at most one task and exit.
  --dry-run                    Print the worker command without running it.
  --plain                      Disable ANSI colors even when stdout is a terminal.
  -h, --help                   Show this help.
USAGE
}

run_worker_mode() {
    local workspace_root="${VIDEO_TRANSLATOR_WORKSPACE_ROOT:-${HOME}/translate-output}"
    local video_translator_bin="${VIDEO_TRANSLATOR_BIN:-${REPO_ROOT}/build/video-translator}"
    local worker_id="${WORKER_ID:-worker-$$}"
    local stages="${STAGES:-audio,asr,translate,export}"
    local poll_ms="${POLL_MS:-1000}"
    local lease_ms="${LEASE_MS:-300000}"
    local max_attempts="${MAX_ATTEMPTS:-2}"
    local once=0
    local dry_run=0
    local worker_cmd=()

    while [ "$#" -gt 0 ]; do
        case "$1" in
            --workspace-root)
                [ "$#" -ge 2 ] || die "--workspace-root requires a path"
                workspace_root="$2"
                shift 2
                ;;
            --video-translator-bin)
                [ "$#" -ge 2 ] || die "--video-translator-bin requires a path"
                video_translator_bin="$2"
                shift 2
                ;;
            --worker-id)
                [ "$#" -ge 2 ] || die "--worker-id requires a value"
                worker_id="$2"
                shift 2
                ;;
            --stages)
                [ "$#" -ge 2 ] || die "--stages requires a comma-separated list"
                stages="$2"
                shift 2
                ;;
            --poll-ms)
                [ "$#" -ge 2 ] || die "--poll-ms requires a value"
                poll_ms="$2"
                shift 2
                ;;
            --lease-ms)
                [ "$#" -ge 2 ] || die "--lease-ms requires a value"
                lease_ms="$2"
                shift 2
                ;;
            --max-attempts)
                [ "$#" -ge 2 ] || die "--max-attempts requires a value"
                max_attempts="$2"
                shift 2
                ;;
            --once)
                once=1
                shift
                ;;
            --dry-run)
                dry_run=1
                shift
                ;;
            --plain)
                UI_PLAIN=1
                shift
                ;;
            -h|--help)
                worker_usage
                exit 0
                ;;
            *)
                die "unknown worker option: $1"
                ;;
        esac
    done

    ui_init

    worker_cmd=(
        "${video_translator_bin}"
        queue-worker
        --workspace-root "${workspace_root}"
        --worker-id "${worker_id}"
        --stages "${stages}"
        --poll-ms "${poll_ms}"
        --lease-ms "${lease_ms}"
        --max-attempts "${max_attempts}"
    )

    if [ "${once}" -eq 1 ]; then
        worker_cmd+=(--once)
    fi

    if [ "${dry_run}" -eq 1 ]; then
        ui_warn "DRY RUN: queue worker will not be started."
        printf '%s\n' "$(ui_quote_command "${worker_cmd[@]}")"
        exit 0
    fi

    require_executable "video-translator" "${video_translator_bin}"

    ui_title "Local Queue Worker"
    ui_kv "Workspace" "$(ui_path "${workspace_root}")"
    ui_kv "Worker" "${worker_id}"
    ui_kv "Stages" "${stages}"
    ui_command_if_verbose "Command" "${worker_cmd[@]}"

    exec "${worker_cmd[@]}"
}

performance_usage() {
    cat <<'USAGE'
Usage:
  scripts/run.sh performance [options]

Print a terminal summary of the latest video-translator performance metrics.

Options:
  --db PATH              Read this job.sqlite directly.
  --workspace-root PATH  Find the newest job.sqlite below this workspace.
                         Default: $VIDEO_TRANSLATOR_WORKSPACE_ROOT or ~/translate-output.
  --sqlite PATH          sqlite3 executable. Default: sqlite3.
  --limit N              Number of slow LLM segments to show. Default: 5.
  --plain                Disable ANSI colors even when stdout is a terminal.
  -h, --help             Show this help.

Examples:
  scripts/run.sh performance
  scripts/run.sh performance --db ~/translate-output/job/job.sqlite
  scripts/run.sh performance --workspace-root ~/translate-output
USAGE
}

require_sqlite() {
    if ! command -v "${SQLITE3}" >/dev/null 2>&1; then
        die "sqlite3 executable not found: ${SQLITE3}"
    fi
}

stat_mtime() {
    stat -f %m "$1" 2>/dev/null || stat -c %Y "$1" 2>/dev/null || printf '0'
}

find_latest_db() {
    local root="$1"
    local latest=""
    local latest_mtime=-1
    local path
    local mtime

    [ -d "${root}" ] || die "workspace root not found: ${root}"

    while IFS= read -r path; do
        mtime="$(stat_mtime "${path}")"
        if [ "${mtime}" -gt "${latest_mtime}" ]; then
            latest="${path}"
            latest_mtime="${mtime}"
        fi
    done < <(find "${root}" -type f -name job.sqlite 2>/dev/null)

    [ -n "${latest}" ] || die "no job.sqlite files found below ${root}"
    printf '%s' "${latest}"
}

sqlite_value() {
    "${SQLITE3}" -batch -noheader "$DB_PATH" "$1"
}

sqlite_rows() {
    "${SQLITE3}" -batch -noheader -separator '|' "$DB_PATH" "$1"
}

format_ms() {
    local ms="${1:-}"
    if [ -z "${ms}" ]; then
        printf 'N/A'
    elif [ "${ms}" -ge 1000 ]; then
        awk "BEGIN { printf \"%.1fs\", ${ms} / 1000 }"
    else
        printf '%sms' "${ms}"
    fi
}

print_stage_timings() {
    local rows
    local name
    local status
    local duration
    local count

    rows="$(sqlite_rows "
        SELECT name, status, COALESCE(duration_ms, ''), COALESCE(item_count, '')
        FROM performance_events
        WHERE kind = 'stage'
        ORDER BY id ASC;
    ")"

    ui_section "Stage timings"
    if [ -z "${rows}" ]; then
        printf '  No stage metrics.\n'
        return
    fi

    while IFS='|' read -r name status duration count; do
        [ -n "${name}" ] || continue
        printf '  %-12s %-10s %-8s' "${name}" "${status}" "$(format_ms "${duration}")"
        if [ -n "${count}" ]; then
            printf ' items=%s' "${count}"
        fi
        printf '\n'
    done <<<"${rows}"
}

print_whisper_summary() {
    local row
    local status
    local duration
    local model
    local count

    row="$(sqlite_rows "
        SELECT status, COALESCE(duration_ms, ''), COALESCE(model, ''), COALESCE(item_count, '')
        FROM performance_events
        WHERE kind = 'process' AND name = 'whispercpp'
        ORDER BY id DESC
        LIMIT 1;
    ")"

    ui_section "Whisper"
    if [ -z "${row}" ]; then
        printf '  No Whisper process metrics.\n'
        return
    fi

    IFS='|' read -r status duration model count <<<"${row}"
    ui_kv "Status" "${status}"
    ui_kv "Duration" "$(format_ms "${duration}")"
    ui_kv "Model" "${model:-N/A}"
    ui_kv "Segments" "${count:-N/A}"
}

print_llm_summary() {
    local count
    local row
    local total
    local succeeded
    local failed
    local avg_ms
    local slowest_ms
    local prompt_tokens
    local completion_tokens
    local total_tokens
    local tokens_per_sec
    local provider
    local model
    local source_rows
    local slow_rows
    local segment_id
    local duration
    local completion
    local segment_tps
    local token_source

    count="$(sqlite_value "SELECT COUNT(*) FROM performance_events WHERE kind = 'llm_segment';")"

    ui_section "LLM"
    if [ "${count}" -eq 0 ]; then
        printf '  No LLM segment metrics.\n'
        return
    fi

    row="$(sqlite_rows "
        SELECT
            COUNT(*),
            SUM(CASE WHEN status = 'succeeded' THEN 1 ELSE 0 END),
            SUM(CASE WHEN status = 'failed' THEN 1 ELSE 0 END),
            ROUND(AVG(duration_ms), 1),
            MAX(duration_ms),
            SUM(COALESCE(prompt_tokens, 0)),
            SUM(COALESCE(completion_tokens, 0)),
            SUM(COALESCE(total_tokens, 0)),
            printf('%.2f', SUM(COALESCE(completion_tokens, 0)) * 1000.0 /
                NULLIF(SUM(COALESCE(duration_ms, 0)), 0))
        FROM performance_events
        WHERE kind = 'llm_segment';
    ")"
    IFS='|' read -r total succeeded failed avg_ms slowest_ms prompt_tokens completion_tokens total_tokens tokens_per_sec <<<"${row}"

    row="$(sqlite_rows "
        SELECT COALESCE(provider, ''), COALESCE(model, '')
        FROM performance_events
        WHERE kind = 'llm_segment'
        ORDER BY id DESC
        LIMIT 1;
    ")"
    IFS='|' read -r provider model <<<"${row}"

    ui_kv "Model" "${provider:-N/A} / ${model:-N/A}"
    ui_kv "Segments" "${succeeded}/${total} succeeded, ${failed} failed"
    ui_kv "Avg latency" "$(format_ms "${avg_ms%.*}")"
    ui_kv "Slowest" "$(format_ms "${slowest_ms}")"
    ui_kv "Tokens" "prompt ${prompt_tokens}, completion ${completion_tokens}, total ${total_tokens}"
    ui_kv "Tokens/sec" "${tokens_per_sec:-N/A}"

    source_rows="$(sqlite_rows "
        SELECT COALESCE(token_source, 'unavailable'), COUNT(*)
        FROM performance_events
        WHERE kind = 'llm_segment'
        GROUP BY COALESCE(token_source, 'unavailable')
        ORDER BY 1;
    ")"
    if [ -n "${source_rows}" ]; then
        ui_kv "Token source" "$(printf '%s' "${source_rows}" | tr '\n' ' ' | sed 's/|/:/g; s/[[:space:]]$//')"
    fi

    slow_rows="$(sqlite_rows "
        SELECT
            COALESCE(segment_id, ''),
            COALESCE(duration_ms, ''),
            COALESCE(completion_tokens, ''),
            COALESCE(printf('%.2f', tokens_per_second), ''),
            COALESCE(token_source, '')
        FROM performance_events
        WHERE kind = 'llm_segment'
        ORDER BY duration_ms DESC
        LIMIT ${LIMIT};
    ")"
    if [ -n "${slow_rows}" ]; then
        printf '\n  Slow segments\n'
        while IFS='|' read -r segment_id duration completion segment_tps token_source; do
            [ -n "${segment_id}" ] || continue
            printf '  %-12s %-8s completion=%s tps=%s source=%s\n' \
                "${segment_id}" "$(format_ms "${duration}")" \
                "${completion:-N/A}" "${segment_tps:-N/A}" "${token_source:-N/A}"
        done <<<"${slow_rows}"
    fi
}

run_performance_mode() {
    DB_PATH=""
    WORKSPACE_ROOT="${VIDEO_TRANSLATOR_WORKSPACE_ROOT:-${HOME}/translate-output}"
    SQLITE3="${SQLITE3:-sqlite3}"
    LIMIT=5

    while [ "$#" -gt 0 ]; do
        case "$1" in
            --db)
                [ "$#" -ge 2 ] || die "--db requires a path"
                DB_PATH="$2"
                shift 2
                ;;
            --workspace-root)
                [ "$#" -ge 2 ] || die "--workspace-root requires a path"
                WORKSPACE_ROOT="$2"
                shift 2
                ;;
            --sqlite)
                [ "$#" -ge 2 ] || die "--sqlite requires a path"
                SQLITE3="$2"
                shift 2
                ;;
            --limit)
                [ "$#" -ge 2 ] || die "--limit requires a number"
                LIMIT="$2"
                case "${LIMIT}" in
                    ''|*[!0-9]*)
                        die "--limit must be a non-negative integer"
                        ;;
                esac
                shift 2
                ;;
            --plain)
                UI_PLAIN=1
                shift
                ;;
            -h|--help)
                performance_usage
                exit 0
                ;;
            *)
                die "unknown performance argument: $1"
                ;;
        esac
    done

    ui_init
    require_sqlite

    if [ -z "${DB_PATH}" ]; then
        DB_PATH="$(find_latest_db "${WORKSPACE_ROOT}")"
    fi

    [ -f "${DB_PATH}" ] || die "job database not found: ${DB_PATH}"

    if [ "$(sqlite_value "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = 'performance_events';")" -eq 0 ]; then
        die "performance_events table not found in ${DB_PATH}"
    fi

    ui_title "Performance Summary"
    ui_kv "Database" "$(ui_path "${DB_PATH}")"

    print_stage_timings
    print_whisper_summary
    print_llm_summary
}

set_input_path() {
    local kind="$1"
    local path="$2"

    if [ -n "${VIDEO}" ] || [ -n "${ROOT_DIR}" ] || [ -n "${POSITIONAL_INPUT}" ]; then
        die "multiple input paths provided"
    fi

    case "${kind}" in
        video)
            VIDEO="${path}"
            ;;
        dir)
            ROOT_DIR="${path}"
            ;;
        positional)
            POSITIONAL_INPUT="${path}"
            ;;
        *)
            die "unknown input kind: ${kind}"
            ;;
    esac
}

require_file() {
    local label="$1"
    local path="$2"
    [ -f "${path}" ] || die "${label} not found: ${path}"
}

require_directory() {
    local label="$1"
    local path="$2"
    [ -d "${path}" ] || die "${label} not found: ${path}"
}

require_executable() {
    local label="$1"
    local path="$2"
    [ -x "${path}" ] || die "${label} is not executable: ${path}"
}

preflight_usage() {
    cat <<'USAGE'
Usage:
  scripts/run.sh preflight [options]

Validates the executable and model paths required by Web queue submissions.

Options:
  --video-translator-bin PATH  video-translator executable.
  --ffmpeg PATH                ffmpeg executable.
  --curl PATH                  curl executable.
  --whisper-cli PATH           whisper.cpp CLI executable.
  --whisper-model PATH         whisper.cpp model file.
  --llama-server PATH          llama.cpp server executable.
  --llama-model PATH           llama.cpp model file.
  --json                       Write one machine-readable JSON document.
  --plain                      Disable ANSI colors.
  -h, --help                   Show this help.
USAGE
}

queue_drain_usage() {
    cat <<'USAGE'
Usage:
  scripts/run.sh queue-drain --worker-id ID [options]

Selects the first available translator endpoint route, then runs exactly one
draining whole-stage worker. TRANSLATOR_ENDPOINTS is an ordered,
comma-separated route list: "local" starts or reuses llama.cpp, and
"NAME|BASE_URL[|MODEL]" uses an OpenAI-compatible endpoint whose /models
response lists MODEL (default: --translator-model). Default: local

Options:
  --worker-id ID               Required worker identifier used for lease cleanup.
  --workspace-root PATH        Queue/artifact root. Default: $HOME/translate-output
  --video-translator-bin PATH  video-translator executable.
  --ffmpeg PATH                ffmpeg executable.
  --curl PATH                  curl executable.
  --whisper-cli PATH           whisper.cpp CLI executable.
  --whisper-model PATH         whisper.cpp model file.
  --llama-server PATH          llama.cpp server executable.
  --llama-model PATH           llama.cpp model file.
  --host HOST                  llama.cpp host. Default: 127.0.0.1
  --port PORT                  llama.cpp port. Default: 18080
  --translator-model NAME      llama.cpp model alias. Default: qwen3.8-27b-local
  --context TOKENS             llama.cpp context size. Default: 4096
  --ngl VALUE                  llama.cpp -ngl value. Default: all
  --no-start-server            Require an already healthy llama.cpp server.
  --json-events                Reserve stdout for bounded JSON endpoint events.
  --plain                      Disable ANSI colors.
  -h, --help                   Show this help.
USAGE
}

json_escape() {
    local value="$1"
    local output=""
    local byte escaped code index
    local LC_ALL=C

    for ((index = 0; index < ${#value}; index += 1)); do
        byte="${value:index:1}"
        case "${byte}" in
            '"') escaped='\"' ;;
            \\) escaped='\\' ;;
            $'\b') escaped='\b' ;;
            $'\t') escaped='\t' ;;
            $'\n') escaped='\n' ;;
            $'\f') escaped='\f' ;;
            $'\r') escaped='\r' ;;
            *)
                printf -v code '%d' "'${byte}"
                if ((code < 0)); then
                    code=$((code + 256))
                fi
                if ((code < 0x20)); then
                    printf -v escaped '\\u%04x' "${code}"
                else
                    escaped="${byte}"
                fi
                ;;
        esac
        output+="${escaped}"
    done
    printf '%s' "${output}"
}

add_preflight_error() {
    PREFLIGHT_ERROR_NAMES+=("$1")
    PREFLIGHT_ERROR_PATHS+=("$2")
    PREFLIGHT_ERROR_MESSAGES+=("$3")
}

check_preflight_executable() {
    local name="$1"
    local path="$2"
    if [ ! -f "${path}" ]; then
        add_preflight_error "${name}" "${path}" "executable file not found"
    elif [ ! -x "${path}" ]; then
        add_preflight_error "${name}" "${path}" "file is not executable"
    fi
}

check_preflight_file() {
    local name="$1"
    local path="$2"
    if [ ! -f "${path}" ]; then
        add_preflight_error "${name}" "${path}" "regular file not found"
    fi
}

collect_preflight_errors() {
    local requires_local=1

    PREFLIGHT_ERROR_NAMES=()
    PREFLIGHT_ERROR_PATHS=()
    PREFLIGHT_ERROR_MESSAGES=()
    check_preflight_executable "video_translator" "${VIDEO_TRANSLATOR_BIN}"
    check_preflight_executable "ffmpeg" "${FFMPEG}"
    check_preflight_executable "curl" "${CURL}"
    check_preflight_executable "whisper_cli" "${WHISPER_CLI}"
    # The local llama.cpp runtime is required only when local is the sole
    # route; as a fallback it merely cannot start a server when incomplete.
    if ! endpoint_broker_load_routes "${TRANSLATOR_ENDPOINTS}" "${TRANSLATOR_MODEL}"; then
        add_preflight_error "translator_endpoints" "${TRANSLATOR_ENDPOINTS}" \
            "${ENDPOINT_ROUTES_ERROR}"
    elif [ "${#ENDPOINT_ROUTE_NAMES[@]}" -gt 1 ] ||
        ! endpoint_broker_routes_include_local; then
        requires_local=0
    fi
    if [ "${requires_local}" -eq 1 ]; then
        check_preflight_executable "llama_server" "${LLAMA_SERVER}"
    fi
    check_preflight_file "whisper_model" "${WHISPER_MODEL}"
    if [ "${requires_local}" -eq 1 ]; then
        check_preflight_file "llama_model" "${LLAMA_MODEL}"
    fi
}

print_preflight_json() {
    local ok="$1"
    local index
    local separator=""

    printf '{"ok":%s,"errors":[' "${ok}"
    for index in "${!PREFLIGHT_ERROR_NAMES[@]}"; do
        printf '%s{"name":"%s","path":"%s","message":"%s"}' \
            "${separator}" \
            "$(json_escape "${PREFLIGHT_ERROR_NAMES[$index]}")" \
            "$(json_escape "${PREFLIGHT_ERROR_PATHS[$index]}")" \
            "$(json_escape "${PREFLIGHT_ERROR_MESSAGES[$index]}")"
        separator=","
    done
    printf ']}\n'
}

print_preflight_diagnostics() {
    local index
    for index in "${!PREFLIGHT_ERROR_NAMES[@]}"; do
        printf 'preflight %s: %s: %s\n' \
            "${PREFLIGHT_ERROR_NAMES[$index]}" \
            "${PREFLIGHT_ERROR_MESSAGES[$index]}" \
            "${PREFLIGHT_ERROR_PATHS[$index]}" >&2
    done
}

run_preflight_mode() {
    local json=0

    while [ "$#" -gt 0 ]; do
        case "$1" in
            --workspace-root)
                [ "$#" -ge 2 ] || die "--workspace-root requires a path"
                WORKSPACE_ROOT="$2"
                shift 2
                ;;
            --video-translator-bin)
                [ "$#" -ge 2 ] || die "--video-translator-bin requires a path"
                VIDEO_TRANSLATOR_BIN="$2"
                shift 2
                ;;
            --ffmpeg)
                [ "$#" -ge 2 ] || die "--ffmpeg requires a path"
                FFMPEG="$2"
                shift 2
                ;;
            --curl)
                [ "$#" -ge 2 ] || die "--curl requires a path"
                CURL="$2"
                shift 2
                ;;
            --whisper-cli)
                [ "$#" -ge 2 ] || die "--whisper-cli requires a path"
                WHISPER_CLI="$2"
                shift 2
                ;;
            --whisper-model)
                [ "$#" -ge 2 ] || die "--whisper-model requires a path"
                WHISPER_MODEL="$2"
                shift 2
                ;;
            --llama-server)
                [ "$#" -ge 2 ] || die "--llama-server requires a path"
                LLAMA_SERVER="$2"
                shift 2
                ;;
            --llama-model)
                [ "$#" -ge 2 ] || die "--llama-model requires a path"
                LLAMA_MODEL="$2"
                shift 2
                ;;
            --translator-model)
                [ "$#" -ge 2 ] || die "--translator-model requires a value"
                TRANSLATOR_MODEL="$2"
                shift 2
                ;;
            --host)
                [ "$#" -ge 2 ] || die "--host requires a value"
                LLAMA_HOST="$2"
                shift 2
                ;;
            --port)
                [ "$#" -ge 2 ] || die "--port requires a value"
                LLAMA_PORT="$2"
                shift 2
                ;;
            --context)
                [ "$#" -ge 2 ] || die "--context requires a value"
                LLAMA_CONTEXT="$2"
                shift 2
                ;;
            --ngl)
                [ "$#" -ge 2 ] || die "--ngl requires a value"
                LLAMA_N_GPU_LAYERS="$2"
                shift 2
                ;;
            --json)
                json=1
                shift
                ;;
            --plain)
                UI_PLAIN=1
                shift
                ;;
            -h|--help)
                preflight_usage
                return 0
                ;;
            *)
                die "unknown preflight option: $1"
                ;;
        esac
    done

    ui_init
    validate_shutdown_deadlines
    collect_preflight_errors
    if [ "${#PREFLIGHT_ERROR_NAMES[@]}" -eq 0 ]; then
        if [ "${json}" -eq 1 ]; then
            print_preflight_json true
        else
            ui_success "Translator runtime preflight passed."
        fi
        return 0
    fi

    print_preflight_diagnostics
    if [ "${json}" -eq 1 ]; then
        print_preflight_json false
    fi
    return 2
}

if [ "$#" -gt 0 ]; then
    case "$1" in
        preflight)
            SPECIAL_MODE="preflight"
            shift
            ;;
        queue-drain)
            SPECIAL_MODE="queue-drain"
            shift
            ;;
        worker|queue-worker)
            shift
            run_worker_mode "$@"
            exit $?
            ;;
        performance|perf)
            shift
            run_performance_mode "$@"
            exit $?
            ;;
        pipeline|local)
            shift
            ;;
        help)
            usage
            exit 0
            ;;
    esac
fi

health_url() {
    printf 'http://%s:%s/health' "${LLAMA_HOST}" "${LLAMA_PORT}"
}

base_url() {
    printf 'http://%s:%s/v1' "${LLAMA_HOST}" "${LLAMA_PORT}"
}

models_url() {
    printf '%s/models' "$(base_url)"
}

server_is_healthy() {
    local models
    local curl_deadline_args=(
        --connect-timeout "${HEALTH_CONNECT_TIMEOUT_SECONDS}"
        --max-time "${HEALTH_MAX_TIME_SECONDS}"
    )

    "${CURL}" -fsS "${curl_deadline_args[@]}" "$(health_url)" >/dev/null 2>&1 || return 1
    models="$("${CURL}" -fsS "${curl_deadline_args[@]}" "$(models_url)" 2>/dev/null)" || return 1

    case "${models}" in
        *"\"id\":\"${TRANSLATOR_MODEL}\""*|*"\"id\": \"${TRANSLATOR_MODEL}\""*)
            return 0
            ;;
    esac

    return 1
}

active_queue_worker_count() {
    local output
    local label
    local count

    if ! output="$("${VIDEO_TRANSLATOR_BIN}" queue-workers \
        --workspace-root "${WORKSPACE_ROOT}" \
        --active-within-ms "${QUEUE_WORKER_ACTIVE_WITHIN_MS}" 2>/dev/null)"; then
        printf '0'
        return
    fi

    while IFS=' ' read -r label count _; do
        if [ "${label}" = "active_workers" ]; then
            case "${count:-0}" in
                ''|*[!0-9]*)
                    printf '0'
                    ;;
                *)
                    printf '%s' "${count}"
                    ;;
            esac
            return
        fi
    done <<<"${output}"

    printf '0'
}

resolve_queue_policy() {
    local count

    case "${QUEUE_POLICY}" in
        never)
            QUEUE_SUBMIT=0
            QUEUE_DECISION="direct"
            ;;
        always)
            QUEUE_SUBMIT=1
            QUEUE_DECISION="queue submit"
            ;;
        auto)
            require_executable "video-translator" "${VIDEO_TRANSLATOR_BIN}"
            count="$(active_queue_worker_count)"
            if [ "${count}" -gt 0 ] 2>/dev/null; then
                QUEUE_SUBMIT=1
                QUEUE_DECISION="auto queue submit (${count} active worker(s))"
            else
                QUEUE_SUBMIT=0
                QUEUE_DECISION="auto direct"
            fi
            ;;
        *)
            die "unknown queue policy: ${QUEUE_POLICY}"
            ;;
    esac
}

is_positive_duration() {
    LC_ALL=C awk -v value="$1" 'BEGIN {
        if (value ~ /^[0-9]+([.][0-9]+)?$/ && value + 0 > 0) exit 0
        exit 1
    }'
}

validate_shutdown_deadlines() {
    local name
    local name_and_value
    local value
    local shutdown_total
    local deadline_values=(
        "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS:${OWNED_PROCESS_TERM_GRACE_SECONDS}"
        "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS:${OWNED_PROCESS_KILL_WAIT_SECONDS}"
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS:${QUEUE_RELEASE_TIMEOUT_SECONDS}"
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS:${QUEUE_RELEASE_TERM_GRACE_SECONDS}"
        "VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS:${QUEUE_WORKER_TERM_GRACE_SECONDS}"
        "VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS:${QUEUE_WORKER_KILL_WAIT_SECONDS}"
        "VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS:${RUNNER_OUTER_GRACE_SECONDS}"
    )

    for name_and_value in "${deadline_values[@]}"; do
        name="${name_and_value%%:*}"
        value="${name_and_value#*:}"
        if ! is_positive_duration "${value}"; then
            die "shutdown deadline ${name} must be a positive decimal number of seconds"
        fi
    done

    shutdown_total="$(LC_ALL=C awk \
        -v worker_term="${QUEUE_WORKER_TERM_GRACE_SECONDS}" \
        -v worker_kill="${QUEUE_WORKER_KILL_WAIT_SECONDS}" \
        -v release_timeout="${QUEUE_RELEASE_TIMEOUT_SECONDS}" \
        -v release_term="${QUEUE_RELEASE_TERM_GRACE_SECONDS}" \
        -v owned_term="${OWNED_PROCESS_TERM_GRACE_SECONDS}" \
        -v owned_kill="${OWNED_PROCESS_KILL_WAIT_SECONDS}" \
        'BEGIN {
            worker_path = worker_term + worker_kill + release_timeout + release_term + owned_kill + owned_term + owned_kill
            readiness_path = owned_kill + release_timeout + release_term + owned_kill + owned_term + owned_kill
            printf "%.6f", (worker_path > readiness_path ? worker_path : readiness_path)
        }')"
    if ! LC_ALL=C awk \
        -v worker_term="${QUEUE_WORKER_TERM_GRACE_SECONDS}" \
        -v worker_kill="${QUEUE_WORKER_KILL_WAIT_SECONDS}" \
        -v release_timeout="${QUEUE_RELEASE_TIMEOUT_SECONDS}" \
        -v release_term="${QUEUE_RELEASE_TERM_GRACE_SECONDS}" \
        -v owned_term="${OWNED_PROCESS_TERM_GRACE_SECONDS}" \
        -v owned_kill="${OWNED_PROCESS_KILL_WAIT_SECONDS}" \
        -v margin="${RUNNER_SHUTDOWN_MARGIN_SECONDS}" \
        -v outer="${RUNNER_OUTER_GRACE_SECONDS}" \
        'BEGIN {
            worker_path = worker_term + worker_kill + release_timeout + release_term + owned_kill + owned_term + owned_kill
            readiness_path = owned_kill + release_timeout + release_term + owned_kill + owned_term + owned_kill
            total = (worker_path > readiness_path ? worker_path : readiness_path)
            exit ! (total + margin < outer)
        }'; then
        die "shutdown deadline configuration requires ${shutdown_total}s plus ${RUNNER_SHUTDOWN_MARGIN_SECONDS}s margin, which must stay below the ${RUNNER_OUTER_GRACE_SECONDS}s outer runner grace"
    fi
}

is_safe_process_id() {
    case "${1:-}" in
        ''|*[!0-9]*|0|1|0*)
            return 1
            ;;
    esac
    return 0
}

signal_process_group() {
    local process_group="$1"
    local signal="$2"
    is_safe_process_id "${process_group}" || return 2
    kill "-${signal}" -- "-${process_group}"
}

process_group_is_alive() {
    local process_group="$1"
    is_safe_process_id "${process_group}" &&
        signal_process_group "${process_group}" 0 >/dev/null 2>&1
}

cancel_isolated_watchdog() {
    local watchdog_pid="$1"
    local term_grace_pid
    local kill_deadline_pid

    [ -z "${watchdog_pid}" ] && return 0
    is_safe_process_id "${watchdog_pid}" || return 2
    if ! process_group_is_alive "${watchdog_pid}" &&
       ! kill -0 "${watchdog_pid}" >/dev/null 2>&1; then
        wait "${watchdog_pid}" 2>/dev/null || true
        return 0
    fi

    if process_group_is_alive "${watchdog_pid}"; then
        signal_process_group "${watchdog_pid}" TERM >/dev/null 2>&1 || true
    else
        kill -TERM "${watchdog_pid}" >/dev/null 2>&1 || true
    fi

    /bin/sleep "${WATCHDOG_CANCEL_TERM_GRACE_SECONDS}" &
    term_grace_pid="$!"
    while { process_group_is_alive "${watchdog_pid}" ||
            kill -0 "${watchdog_pid}" >/dev/null 2>&1; } &&
          kill -0 "${term_grace_pid}" >/dev/null 2>&1; do
        /bin/sleep 0.01
    done
    kill -KILL "${term_grace_pid}" >/dev/null 2>&1 || true
    wait "${term_grace_pid}" 2>/dev/null || true

    if process_group_is_alive "${watchdog_pid}"; then
        signal_process_group "${watchdog_pid}" KILL >/dev/null 2>&1 || true
    fi
    if kill -0 "${watchdog_pid}" >/dev/null 2>&1; then
        kill -KILL "${watchdog_pid}" >/dev/null 2>&1 || true
    fi

    /bin/sleep "${WATCHDOG_CANCEL_KILL_WAIT_SECONDS}" &
    kill_deadline_pid="$!"
    while { process_group_is_alive "${watchdog_pid}" ||
            kill -0 "${watchdog_pid}" >/dev/null 2>&1; } &&
          kill -0 "${kill_deadline_pid}" >/dev/null 2>&1; do
        /bin/sleep 0.01
    done
    kill -KILL "${kill_deadline_pid}" >/dev/null 2>&1 || true
    wait "${kill_deadline_pid}" 2>/dev/null || true

    if process_group_is_alive "${watchdog_pid}" ||
       kill -0 "${watchdog_pid}" >/dev/null 2>&1; then
        return 1
    fi
    wait "${watchdog_pid}" 2>/dev/null || true
    return 0
}

wait_for_owned_process_group_exit() {
    local process_group="$1"
    local leader_pid="$2"
    local term_grace_seconds="$3"
    local kill_wait_seconds="$4"
    local term_deadline_pid
    local kill_deadline_pid

    is_safe_process_id "${process_group}" || return 2
    if [ -n "${leader_pid}" ] && ! is_safe_process_id "${leader_pid}"; then
        return 2
    fi

    set -m
    (
        set +m
        local deadline_sleep_pid=""
        trap 'if [ -n "${deadline_sleep_pid}" ]; then kill -TERM "${deadline_sleep_pid}" >/dev/null 2>&1 || true; wait "${deadline_sleep_pid}" 2>/dev/null || true; fi; exit 0' TERM INT
        sleep "${term_grace_seconds}" &
        deadline_sleep_pid="$!"
        wait "${deadline_sleep_pid}" 2>/dev/null || exit 0
        if process_group_is_alive "${process_group}"; then
            signal_process_group "${process_group}" KILL >/dev/null 2>&1 || true
        fi
    ) >/dev/null 2>&1 &
    term_deadline_pid="$!"
    set +m

    if [ -n "${leader_pid}" ]; then
        wait "${leader_pid}" 2>/dev/null || true
    fi

    while process_group_is_alive "${process_group}" &&
          kill -0 "${term_deadline_pid}" >/dev/null 2>&1; do
        sleep 0.05
    done
    if ! process_group_is_alive "${process_group}"; then
        cancel_isolated_watchdog "${term_deadline_pid}" || return 1
        return 0
    fi
    cancel_isolated_watchdog "${term_deadline_pid}" || return 1
    signal_process_group "${process_group}" KILL >/dev/null 2>&1 || true

    set -m
    (
        set +m
        local deadline_sleep_pid=""
        trap 'if [ -n "${deadline_sleep_pid}" ]; then kill -TERM "${deadline_sleep_pid}" >/dev/null 2>&1 || true; wait "${deadline_sleep_pid}" 2>/dev/null || true; fi; exit 0' TERM INT
        sleep "${kill_wait_seconds}" &
        deadline_sleep_pid="$!"
        wait "${deadline_sleep_pid}" 2>/dev/null || exit 0
    ) >/dev/null 2>&1 &
    kill_deadline_pid="$!"
    set +m
    while process_group_is_alive "${process_group}" &&
          kill -0 "${kill_deadline_pid}" >/dev/null 2>&1; do
        sleep 0.01
    done
    cancel_isolated_watchdog "${kill_deadline_pid}" || return 1
    ! process_group_is_alive "${process_group}"
}

stop_owned_process_group() {
    local process_group="$1"
    local leader_pid="$2"
    local label="$3"
    local term_grace_seconds="${4:-${OWNED_PROCESS_TERM_GRACE_SECONDS}}"
    local kill_wait_seconds="${5:-${OWNED_PROCESS_KILL_WAIT_SECONDS}}"

    if ! is_safe_process_id "${process_group}"; then
        ui_error "Refusing unsafe ${label} process group: ${process_group:-empty}"
        return 1
    fi
    if [ -n "${leader_pid}" ] && ! is_safe_process_id "${leader_pid}"; then
        ui_error "Refusing unsafe ${label} leader PID: ${leader_pid}"
        return 1
    fi

    if process_group_is_alive "${process_group}"; then
        ui_warn "Stopping ${label} process group ${process_group}"
        signal_process_group "${process_group}" TERM >/dev/null 2>&1 || true
    fi
    if ! wait_for_owned_process_group_exit \
        "${process_group}" \
        "${leader_pid}" \
        "${term_grace_seconds}" \
        "${kill_wait_seconds}"; then
        ui_error "${label} process group ${process_group} did not stop."
        return 1
    fi
}

process_group_id_for_pid() {
    local pid="$1"
    local process_group
    is_safe_process_id "${pid}" || return 1
    process_group="$(LC_ALL=C ps -p "${pid}" -o pgid= 2>/dev/null | tr -d '[:space:]')" || return 1
    is_safe_process_id "${process_group}" || return 1
    printf '%s' "${process_group}"
}

process_identity_fingerprint() {
    local pid="$1"
    local identity
    is_safe_process_id "${pid}" || return 1
    identity="$(LC_ALL=C ps -ww -p "${pid}" -o pid= -o pgid= -o lstart= 2>/dev/null)" || return 1
    [ -n "${identity}" ] || return 1
    printf '%s' "${identity}" | cksum | awk '{printf "%s:%s", $1, $2}'
}

process_command_fingerprint() {
    local pid="$1"
    local command
    is_safe_process_id "${pid}" || return 1
    command="$(LC_ALL=C ps -ww -p "${pid}" -o command= 2>/dev/null)" || return 1
    [ -n "${command}" ] || return 1
    printf '%s' "${command}" | cksum | awk '{printf "%s:%s", $1, $2}'
}

write_server_ownership_record() {
    local pid_file="$1"
    local ownership_file="${pid_file}.ownership"
    local pid_tmp="${pid_file}.tmp.$$"
    local ownership_tmp="${ownership_file}.tmp.$$"
    local process_group
    local identity
    local command

    is_safe_process_id "${SERVER_PID}" || die "owned llama.cpp server returned an unsafe PID"
    process_group="$(process_group_id_for_pid "${SERVER_PID}")" ||
        die "could not verify the owned llama.cpp process group"
    [ "${process_group}" = "${SERVER_PID}" ] ||
        die "owned llama.cpp server is not its process-group leader"
    identity="$(process_identity_fingerprint "${SERVER_PID}")" ||
        die "could not fingerprint the owned llama.cpp process identity"
    command="$(process_command_fingerprint "${SERVER_PID}")" ||
        die "could not fingerprint the owned llama.cpp command"
    if [ -z "${SERVER_OWNERSHIP_TOKEN}" ]; then
        SERVER_OWNERSHIP_TOKEN="server-$$-${RANDOM}-${RANDOM}-$(date +%s)"
    fi
    case "${SERVER_OWNERSHIP_TOKEN}" in
        *[!A-Za-z0-9._:-]*)
            die "server ownership token contains unsupported characters"
            ;;
    esac

    mkdir -p "$(dirname -- "${pid_file}")"
    printf '%s\n' "${SERVER_PID}" >"${pid_tmp}"
    printf 'version=1\ntoken=%s\npid=%s\npgid=%s\nidentity=%s\ncommand=%s\n' \
        "${SERVER_OWNERSHIP_TOKEN}" \
        "${SERVER_PID}" \
        "${process_group}" \
        "${identity}" \
        "${command}" >"${ownership_tmp}"
    mv -f "${ownership_tmp}" "${ownership_file}"
    mv -f "${pid_tmp}" "${pid_file}"
}

start_owned_llama_server() {
    local requested_keep_server="${KEEP_SERVER}"
    set -m
    "${LLAMA_CMD[@]}" >"${SERVER_LOG}" 2>&1 &
    SERVER_PID="$!"
    SERVER_PGID="${SERVER_PID}"
    set +m
    SERVER_STARTED=1
    if [ -n "${SERVER_PID_FILE}" ]; then
        KEEP_SERVER=0
        write_server_ownership_record "${SERVER_PID_FILE}"
        KEEP_SERVER="${requested_keep_server}"
    fi
}

cancel_readiness_deadline() {
    local deadline_pid="${READINESS_DEADLINE_PID}"
    local deadline_process_group="${READINESS_DEADLINE_PGID}"

    if [ "${deadline_process_group}" = "${deadline_pid}" ]; then
        if ! cancel_isolated_watchdog "${deadline_pid}"; then
            return 1
        fi
    elif [ -n "${deadline_pid}" ] || [ -n "${deadline_process_group}" ]; then
        return 1
    fi
    READINESS_DEADLINE_PID=""
    READINESS_DEADLINE_PGID=""
}

cleanup_readiness_probe() {
    local probe_pid="${READINESS_PROBE_PID}"
    local probe_process_group="${READINESS_PROBE_PGID}"
    local cleanup_failed=0

    if ! cancel_readiness_deadline; then
        cleanup_failed=1
    fi
    if [ -z "${probe_pid}" ] && [ -z "${probe_process_group}" ]; then
        return "${cleanup_failed}"
    fi
    if ! is_safe_process_id "${probe_pid}" ||
       ! is_safe_process_id "${probe_process_group}"; then
        ui_error "Refusing unsafe readiness probe process ownership."
        return 1
    fi
    if ! process_group_is_alive "${probe_process_group}"; then
        wait "${probe_pid}" 2>/dev/null || true
        READINESS_PROBE_PID=""
        READINESS_PROBE_PGID=""
        return "${cleanup_failed}"
    fi

    signal_process_group "${probe_process_group}" KILL >/dev/null 2>&1 || true
    if ! wait_for_owned_process_group_exit \
        "${probe_process_group}" \
        "${probe_pid}" \
        0 \
        "${OWNED_PROCESS_KILL_WAIT_SECONDS}"; then
        ui_error "Readiness probe process group ${probe_process_group} did not stop."
        return 1
    fi
    READINESS_PROBE_PID=""
    READINESS_PROBE_PGID=""
    return "${cleanup_failed}"
}

cleanup_server() {
    local cleanup_failed=0

    if ! cleanup_readiness_probe; then
        ui_warn "Could not completely stop the llama.cpp readiness probe."
        cleanup_failed=1
    fi
    if [ "${SERVER_STARTED}" -eq 1 ] && [ "${KEEP_SERVER}" -eq 0 ] && [ -n "${SERVER_PID}" ]; then
        if ! stop_owned_process_group \
            "${SERVER_PGID:-${SERVER_PID}}" \
            "${SERVER_PID}" \
            "llama.cpp server"; then
            cleanup_failed=1
        else
            if [ -n "${SERVER_PID_FILE}" ]; then
                rm -f "${SERVER_PID_FILE}" "${SERVER_PID_FILE}.ownership"
            fi
            SERVER_PID=""
            SERVER_PGID=""
        fi
    fi
    return "${cleanup_failed}"
}

handle_pipeline_interrupt() {
    trap '' INT TERM
    ui_warn "Stop requested; cleaning up."
    cleanup_server
    exit 130
}

wait_for_server() {
    local return_on_failure="${1:-0}"
    local deferred_signal=""
    local probe_process_group
    local saved_int_trap
    local saved_term_trap
    local status

    if ! is_positive_duration "${LLAMA_READY_TIMEOUT_SECONDS}"; then
        die "VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS must be a positive decimal number of seconds"
    fi

    saved_int_trap="$(trap -p INT)"
    saved_term_trap="$(trap -p TERM)"
    trap 'deferred_signal=INT' INT
    trap 'deferred_signal=TERM' TERM

    set -m
    (
        while true; do
            if server_is_healthy; then
                exit 0
            fi
            if [ -n "${SERVER_PID}" ] && ! kill -0 "${SERVER_PID}" >/dev/null 2>&1; then
                exit 2
            fi
            sleep 1
        done
    ) &
    READINESS_PROBE_PID="$!"
    READINESS_PROBE_PGID="${READINESS_PROBE_PID}"
    probe_process_group="${READINESS_PROBE_PGID}"
    set +m

    set -m
    (
        set +m
        local deadline_sleep_pid=""
        trap 'if [ -n "${deadline_sleep_pid}" ]; then kill -TERM "${deadline_sleep_pid}" >/dev/null 2>&1 || true; wait "${deadline_sleep_pid}" 2>/dev/null || true; fi; exit 0' TERM INT
        sleep "${LLAMA_READY_TIMEOUT_SECONDS}" &
        deadline_sleep_pid="$!"
        wait "${deadline_sleep_pid}" 2>/dev/null || exit 0
        if process_group_is_alive "${probe_process_group}"; then
            signal_process_group "${probe_process_group}" KILL >/dev/null 2>&1 || true
        fi
    ) >/dev/null 2>&1 &
    READINESS_DEADLINE_PID="$!"
    READINESS_DEADLINE_PGID="${READINESS_DEADLINE_PID}"
    set +m

    if [ -n "${saved_int_trap}" ]; then
        eval "${saved_int_trap}"
    else
        trap - INT
    fi
    if [ -n "${saved_term_trap}" ]; then
        eval "${saved_term_trap}"
    else
        trap - TERM
    fi
    if [ -n "${deferred_signal}" ]; then
        kill "-${deferred_signal}" "$$"
    fi

    if wait "${READINESS_PROBE_PID}" 2>/dev/null; then
        status=0
    else
        status="$?"
    fi
    if ! cleanup_readiness_probe; then
        ui_error "Could not stop the llama.cpp readiness probe."
        exit 1
    fi

    if [ "${status}" -eq 0 ]; then
        ui_success "llama.cpp server is healthy at $(health_url)"
        return 0
    fi
    if [ "${status}" -eq 2 ]; then
        ui_error "llama.cpp server exited before becoming healthy."
        if [ -f "${SERVER_LOG}" ]; then
            printf 'Last server log lines:\n' >&2
            tail -n 40 "${SERVER_LOG}" >&2 || true
        fi
        if [ "${return_on_failure}" -eq 1 ]; then
            return 2
        fi
        exit 1
    fi

    ui_error "Timed out waiting for llama.cpp server at $(health_url)"
    if [ -f "${SERVER_LOG}" ]; then
        printf 'Last server log lines:\n' >&2
        tail -n 40 "${SERVER_LOG}" >&2 || true
    fi
    if [ "${return_on_failure}" -eq 1 ]; then
        return 1
    fi
    exit 1
}

same_stem_srt() {
    local video="$1"
    printf '%s.srt' "${video%.*}"
}

probe_audio_stream() {
    local video="$1"
    local output

    if output="$("${FFMPEG}" -v error -i "${video}" -map 0:a:0 -frames:a 1 -f null - 2>&1)"; then
        return 0
    fi

    case "${output}" in
        *"matches no streams"*)
            return 1
            ;;
        *)
            return 2
            ;;
    esac
}

scan_tree() {
    local video
    local srt
    while IFS= read -r -d '' video; do
        TOTAL_MP4=$((TOTAL_MP4 + 1))
        srt="$(same_stem_srt "${video}")"
        if [ -f "${srt}" ] && [ "${RETRANSLATE}" -ne 1 ]; then
            SKIPPED_SRT=$((SKIPPED_SRT + 1))
        else
            PENDING_VIDEOS+=("${video}")
        fi
    done < <(find "${ROOT_DIR}" -type f -iname '*.mp4' -print0)
}

print_scan_summary() {
    printf 'Scan root: %s\n' "$(ui_path "${ROOT_DIR}")"
    printf 'Total MP4 files: %d\n' "${TOTAL_MP4}"
    printf 'Already subtitled: %d\n' "${SKIPPED_SRT}"
    printf 'Pending: %d\n' "${#PENDING_VIDEOS[@]}"
}

print_pending_files() {
    local video
    if [ "${#PENDING_VIDEOS[@]}" -eq 0 ]; then
        return
    fi

    ui_section "Pending files"
    for video in "${PENDING_VIDEOS[@]}"; do
        printf '  %s\n' "$(ui_path "${video}")"
    done
}

validate_runtime_paths() {
    local require_pipeline_script="${1:-0}"

    if [ "${require_pipeline_script}" -eq 1 ]; then
        require_executable "pipeline script" "${PIPELINE_SCRIPT}"
    fi
    require_executable "video-translator" "${VIDEO_TRANSLATOR_BIN}"
    require_executable "ffmpeg" "${FFMPEG}"
    require_executable "curl" "${CURL}"
    case "${ASR_BACKEND}" in
        whispercpp)
            require_executable "whisper-cli" "${WHISPER_CLI}"
            require_file "whisper model" "${WHISPER_MODEL}"
            ;;
        *)
            die "unknown ASR backend: ${ASR_BACKEND}"
            ;;
    esac
    if [ "${QUEUE_SUBMIT}" -ne 1 ]; then
        require_executable "llama-server" "${LLAMA_SERVER}"
        require_file "llama model" "${LLAMA_MODEL}"
    fi
    if [ "${SHOW_PERFORMANCE}" -eq 1 ] && [ -n "${SHOW_PERFORMANCE_SCRIPT}" ]; then
        require_executable "performance summary script" "${SHOW_PERFORMANCE_SCRIPT}"
    fi
}

build_llama_command() {
    LLAMA_CMD=(
        "${LLAMA_SERVER}"
        -m "${LLAMA_MODEL}"
        --host "${LLAMA_HOST}"
        --port "${LLAMA_PORT}"
        --alias "${TRANSLATOR_MODEL}"
        -ngl "${LLAMA_N_GPU_LAYERS}"
        -c "${LLAMA_CONTEXT}"
        --reasoning off
        --no-warmup
    )
}

build_single_commands() {
    build_llama_command

    if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
        PIPELINE_CMD=(
            "${VIDEO_TRANSLATOR_BIN}"
            queue-submit
            --workspace-root "${WORKSPACE_ROOT}"
            --queue-mode "${QUEUE_MODE}"
            --asr-backend "${ASR_BACKEND}"
            --ffmpeg "${FFMPEG}"
            --curl "${CURL}"
            --translator llamacpp
            --translator-model "${TRANSLATOR_MODEL}"
            --translator-base-url "$(base_url)"
        )
    else
        PIPELINE_CMD=(
            "${VIDEO_TRANSLATOR_BIN}"
            --workspace-root "${WORKSPACE_ROOT}"
            --asr-backend "${ASR_BACKEND}"
            --ffmpeg "${FFMPEG}"
            --curl "${CURL}"
            --translator llamacpp
            --translator-model "${TRANSLATOR_MODEL}"
            --translator-base-url "$(base_url)"
        )
    fi

    if [ "${QUEUE_SUBMIT}" -eq 1 ] && [ -n "${TRANSLATOR_ENDPOINT_POLICY}" ]; then
        PIPELINE_CMD+=(
            --translator-endpoint-policy "${TRANSLATOR_ENDPOINT_POLICY}"
        )
    fi

    PIPELINE_CMD+=(--whisper-cli "${WHISPER_CLI}" --whisper-model "${WHISPER_MODEL}")

    if [ -n "${RESUME_FLAG}" ]; then
        PIPELINE_CMD+=("${RESUME_FLAG}")
    fi
    if [ "${RETRANSLATE}" -eq 1 ]; then
        PIPELINE_CMD+=(--retranslate)
    fi
    if [ "${EXPORT_JA_SRT}" -eq 1 ]; then
        PIPELINE_CMD+=(--export-ja-srt)
    fi
    if [ "${KEEP_WORKSPACE_AUDIO}" -eq 1 ]; then
        PIPELINE_CMD+=(--keep-workspace-audio)
    fi
    if [ "${CONTAINMENT_OPTION_SET}" -eq 1 ]; then
        PIPELINE_CMD+=(
            --containment-policy "${CONTAINMENT_POLICY}"
            --logical-input-path "${LOGICAL_INPUT_PATH}"
            --permitted-library-root "${PERMITTED_LIBRARY_ROOT}"
            --permitted-library-root-device "${PERMITTED_LIBRARY_ROOT_DEVICE}"
            --permitted-library-root-inode "${PERMITTED_LIBRARY_ROOT_INODE}"
            --input-device "${INPUT_DEVICE}"
            --input-inode "${INPUT_INODE}"
        )
    fi

    PIPELINE_CMD+=("${VIDEO}")
}

release_queue_worker_leases() {
    local release_pid
    local release_process_group
    local release_deadline_pid
    local status
    local watchdog_cleanup_failed=0

    set -m
    "${VIDEO_TRANSLATOR_BIN}" queue-release-worker \
        --workspace-root "${WORKSPACE_ROOT}" \
        --worker-id "${DRAIN_WORKER_ID}" >/dev/null &
    release_pid="$!"
    release_process_group="${release_pid}"
    set +m

    set -m
    (
        set +m
        local deadline_sleep_pid=""
        trap 'if [ -n "${deadline_sleep_pid}" ]; then kill -TERM "${deadline_sleep_pid}" >/dev/null 2>&1 || true; wait "${deadline_sleep_pid}" 2>/dev/null || true; fi; exit 0' TERM INT
        sleep "${QUEUE_RELEASE_TIMEOUT_SECONDS}" &
        deadline_sleep_pid="$!"
        wait "${deadline_sleep_pid}" 2>/dev/null || exit 0
        if process_group_is_alive "${release_process_group}"; then
            signal_process_group "${release_process_group}" TERM >/dev/null 2>&1 || true
        fi
        sleep "${QUEUE_RELEASE_TERM_GRACE_SECONDS}" &
        deadline_sleep_pid="$!"
        wait "${deadline_sleep_pid}" 2>/dev/null || exit 0
        if process_group_is_alive "${release_process_group}"; then
            signal_process_group "${release_process_group}" KILL >/dev/null 2>&1 || true
        fi
    ) >/dev/null 2>&1 &
    release_deadline_pid="$!"
    set +m

    if wait "${release_pid}" 2>/dev/null; then
        status=0
    else
        status="$?"
    fi
    if ! cancel_isolated_watchdog "${release_deadline_pid}"; then
        watchdog_cleanup_failed=1
    fi
    if process_group_is_alive "${release_process_group}"; then
        signal_process_group "${release_process_group}" KILL >/dev/null 2>&1 || true
        wait_for_owned_process_group_exit \
            "${release_process_group}" \
            "" \
            0 \
            "${OWNED_PROCESS_KILL_WAIT_SECONDS}" || return 1
    fi
    if [ "${watchdog_cleanup_failed}" -ne 0 ]; then
        return 1
    fi
    return "${status}"
}

cleanup_queue_drain() {
    local worker_tree_stopped=1
    local cleanup_failed=0

    trap '' INT TERM
    if [ "${DRAIN_CLEANED}" -eq 1 ]; then
        return
    fi
    DRAIN_CLEANED=1

    if ! cleanup_readiness_probe; then
        ui_warn "Could not completely stop the llama.cpp readiness probe."
        cleanup_failed=1
    fi

    if process_group_is_alive "${DRAIN_WORKER_PGID}"; then
        if ! wait_for_queue_worker_group_exit; then
            worker_tree_stopped=0
            cleanup_failed=1
            ui_error "Queue worker process group ${DRAIN_WORKER_PGID} did not stop."
        fi
    elif is_safe_process_id "${DRAIN_WORKER_PID}"; then
        wait "${DRAIN_WORKER_PID}" 2>/dev/null || true
        DRAIN_WORKER_PID=""
    fi

    if [ "${worker_tree_stopped}" -eq 1 ] &&
       [ "${DRAIN_WORKER_LAUNCHED}" -eq 1 ] &&
       [ -n "${DRAIN_WORKER_ID}" ]; then
        if ! release_queue_worker_leases; then
            ui_warn "Could not release leases for worker ${DRAIN_WORKER_ID}."
            cleanup_failed=1
        fi
    elif [ "${DRAIN_WORKER_LAUNCHED}" -eq 1 ] && [ -n "${DRAIN_WORKER_ID}" ]; then
        ui_warn "Leaving worker leases in place because its process group is still active."
    fi

    if ! cleanup_server; then
        cleanup_failed=1
    fi
    return "${cleanup_failed}"
}

exit_after_queue_drain_cleanup() {
    local original_status="$?"

    trap - EXIT
    if ! cleanup_queue_drain; then
        exit "${QUEUE_DRAIN_CLEANUP_FAILURE_STATUS}"
    fi
    exit "${original_status}"
}

queue_worker_group_is_alive() {
    process_group_is_alive "${DRAIN_WORKER_PGID}"
}

wait_for_queue_worker_group_exit() {
    local leader_pid="${DRAIN_WORKER_PID}"
    if stop_owned_process_group \
        "${DRAIN_WORKER_PGID}" \
        "${leader_pid}" \
        "queue worker" \
        "${QUEUE_WORKER_TERM_GRACE_SECONDS}" \
        "${QUEUE_WORKER_KILL_WAIT_SECONDS}"; then
        DRAIN_WORKER_PID=""
        return 0
    fi
    return 1
}

handle_queue_drain_interrupt() {
    trap '' INT TERM
    ui_warn "Stop requested; pausing the queue drain."
    exit 130
}

# Probes the preferred port and the managed range, reusing a compatible
# llama.cpp endpoint or starting an owned one on the first free candidate.
# Sets DRAIN_ENDPOINT_BASE_URL only on success; callers must not invoke it as a
# condition so that errexit still applies to server startup.
select_local_drain_endpoint() {
    local can_start="${START_SERVER}"
    local candidate_port
    local probe_status
    local preferred_port="${LLAMA_PORT}"
    local selected=0

    if [ "${can_start}" -eq 1 ] &&
        { [ ! -x "${LLAMA_SERVER}" ] || [ ! -f "${LLAMA_MODEL}" ]; }; then
        can_start=0
        ui_warn "Local llama.cpp runtime is incomplete; only reusing a running server"
    fi

    while IFS= read -r candidate_port; do
        LLAMA_PORT="${candidate_port}"
        if endpoint_broker_probe "${LLAMA_HOST}" "${LLAMA_PORT}" "${TRANSLATOR_MODEL}"; then
            DRAIN_ENDPOINT_ACTION="reused"
            selected=1
            ui_success "Using existing llama.cpp server at $(health_url)"
            break
        else
            probe_status="$?"
        fi

        if [ "${probe_status}" -eq 10 ]; then
            if [ "${JSON_EVENTS}" -eq 1 ]; then
                endpoint_broker_emit_rejection \
                    "${LLAMA_PORT}" "incompatible_http" >&3
            fi
            ui_warn "Skipping incompatible service at $(base_url)"
            continue
        fi

        if [ "${can_start}" -ne 1 ]; then
            if [ "${JSON_EVENTS}" -eq 1 ]; then
                endpoint_broker_emit_rejection \
                    "${LLAMA_PORT}" "transport_unavailable" >&3
            fi
            continue
        fi

        build_llama_command
        SERVER_LOG="${WORKSPACE_ROOT}/_server-logs/llama-server-${LLAMA_PORT}.log"
        ui_info "Starting llama.cpp server on port ${LLAMA_PORT}"
        ui_kv "Log" "$(ui_path "${SERVER_LOG}")"
        ui_command_if_verbose "Command" "${LLAMA_CMD[@]}"
        start_owned_llama_server
        if wait_for_server 1; then
            DRAIN_ENDPOINT_ACTION="started"
            selected=1
            break
        else
            probe_status="$?"
        fi

        if [ "${JSON_EVENTS}" -eq 1 ]; then
            endpoint_broker_emit_rejection "${LLAMA_PORT}" "startup_failed" >&3
        fi
        if ! cleanup_server; then
            die "could not clean up failed llama.cpp candidate on port ${LLAMA_PORT}"
        fi
        SERVER_STARTED=0
        SERVER_PID=""
        SERVER_PGID=""
        if [ "${probe_status}" -ne 2 ]; then
            break
        fi
    done < <(endpoint_broker_candidate_ports "${preferred_port}")

    if [ "${selected}" -eq 1 ]; then
        DRAIN_ENDPOINT_BASE_URL="$(base_url)"
    else
        LLAMA_PORT="${preferred_port}"
    fi
}

run_queue_drain_mode() {
    local endpoint_selected=0
    local probe_status
    local route_category
    local route_index
    local route_model
    local route_name
    local route_tried=()
    local route_url
    local status
    local worker_command=()

    DRAIN_WORKER_ID="${WORKER_ID:-}"
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --workspace-root)
                [ "$#" -ge 2 ] || die "--workspace-root requires a path"
                WORKSPACE_ROOT="$2"
                shift 2
                ;;
            --video-translator-bin)
                [ "$#" -ge 2 ] || die "--video-translator-bin requires a path"
                VIDEO_TRANSLATOR_BIN="$2"
                shift 2
                ;;
            --ffmpeg)
                [ "$#" -ge 2 ] || die "--ffmpeg requires a path"
                FFMPEG="$2"
                shift 2
                ;;
            --curl)
                [ "$#" -ge 2 ] || die "--curl requires a path"
                CURL="$2"
                shift 2
                ;;
            --whisper-cli)
                [ "$#" -ge 2 ] || die "--whisper-cli requires a path"
                WHISPER_CLI="$2"
                shift 2
                ;;
            --whisper-model)
                [ "$#" -ge 2 ] || die "--whisper-model requires a path"
                WHISPER_MODEL="$2"
                shift 2
                ;;
            --llama-server)
                [ "$#" -ge 2 ] || die "--llama-server requires a path"
                LLAMA_SERVER="$2"
                shift 2
                ;;
            --llama-model)
                [ "$#" -ge 2 ] || die "--llama-model requires a path"
                LLAMA_MODEL="$2"
                shift 2
                ;;
            --worker-id)
                [ "$#" -ge 2 ] || die "--worker-id requires a value"
                DRAIN_WORKER_ID="$2"
                shift 2
                ;;
            --host)
                [ "$#" -ge 2 ] || die "--host requires a value"
                LLAMA_HOST="$2"
                shift 2
                ;;
            --port)
                [ "$#" -ge 2 ] || die "--port requires a value"
                LLAMA_PORT="$2"
                shift 2
                ;;
            --translator-model)
                [ "$#" -ge 2 ] || die "--translator-model requires a value"
                TRANSLATOR_MODEL="$2"
                shift 2
                ;;
            --context)
                [ "$#" -ge 2 ] || die "--context requires a value"
                LLAMA_CONTEXT="$2"
                shift 2
                ;;
            --ngl)
                [ "$#" -ge 2 ] || die "--ngl requires a value"
                LLAMA_N_GPU_LAYERS="$2"
                shift 2
                ;;
            --no-start-server)
                START_SERVER=0
                shift
                ;;
            --json-events)
                JSON_EVENTS=1
                shift
                ;;
            --plain)
                UI_PLAIN=1
                shift
                ;;
            -h|--help)
                queue_drain_usage
                return 0
                ;;
            *)
                die "unknown queue-drain option: $1"
                ;;
        esac
    done

    [ -n "${DRAIN_WORKER_ID}" ] || die "queue-drain requires --worker-id ID"
    if [ "${JSON_EVENTS}" -eq 1 ]; then
        exec 3>&1
        exec 1>&2
    fi
    ui_init
    validate_shutdown_deadlines
    collect_preflight_errors
    if [ "${#PREFLIGHT_ERROR_NAMES[@]}" -ne 0 ]; then
        print_preflight_diagnostics
        return 2
    fi

    mkdir -p "${WORKSPACE_ROOT}/_server-logs"
    trap exit_after_queue_drain_cleanup EXIT
    trap handle_queue_drain_interrupt INT TERM

    ui_title "Whole-Video Queue Drain"
    ui_kv "Workspace" "$(ui_path "${WORKSPACE_ROOT}")"
    ui_kv "Worker" "${DRAIN_WORKER_ID}"
    ui_section "Server"
    for route_index in "${!ENDPOINT_ROUTE_NAMES[@]}"; do
        route_name="${ENDPOINT_ROUTE_NAMES[$route_index]}"
        route_tried+=("${route_name}")
        if [ "${route_name}" = "local" ]; then
            select_local_drain_endpoint
            if [ -n "${DRAIN_ENDPOINT_BASE_URL}" ]; then
                endpoint_selected=1
                break
            fi
            continue
        fi

        route_url="${ENDPOINT_ROUTE_URLS[$route_index]}"
        route_model="${ENDPOINT_ROUTE_MODELS[$route_index]}"
        if endpoint_broker_probe_remote "${route_url}" "${route_model}"; then
            DRAIN_ENDPOINT_ACTION="remote"
            DRAIN_ENDPOINT_BASE_URL="${route_url}"
            TRANSLATOR_MODEL="${route_model}"
            endpoint_selected=1
            ui_success "Using ${route_name} endpoint at ${route_url} (${route_model})"
            break
        else
            probe_status="$?"
        fi
        if [ "${probe_status}" -eq 10 ]; then
            route_category="incompatible_http"
            ui_warn "Skipping ${route_name}: ${route_url} does not serve ${route_model}"
        else
            route_category="transport_unavailable"
            ui_warn "Skipping ${route_name}: ${route_url} is unreachable"
        fi
        if [ "${JSON_EVENTS}" -eq 1 ]; then
            endpoint_broker_emit_route_rejection "${route_name}" "${route_category}" >&3
        fi
    done

    if [ "${endpoint_selected}" -ne 1 ]; then
        local exhausted_category="endpoint_routes_exhausted"
        local exhausted_message
        if [ "${#ENDPOINT_ROUTE_NAMES[@]}" -eq 1 ] && [ "${ENDPOINT_ROUTE_NAMES[0]}" = "local" ]; then
            exhausted_category="endpoint_range_exhausted"
            exhausted_message="No compatible ${TRANSLATOR_MODEL} endpoint found on ${LLAMA_HOST} ports 18080..18089"
        else
            exhausted_message="No translator endpoint route is available (tried: $(IFS=,; printf '%s' "${route_tried[*]}"))"
        fi
        if [ "${JSON_EVENTS}" -eq 1 ]; then
            endpoint_broker_emit_error "${exhausted_category}" "${exhausted_message}" >&3
        fi
        die "${exhausted_message}"
    fi

    if [ "${JSON_EVENTS}" -eq 1 ]; then
        endpoint_broker_emit_endpoint \
            "${DRAIN_ENDPOINT_ACTION}" "${TRANSLATOR_MODEL}" "${DRAIN_ENDPOINT_BASE_URL}" >&3
    fi
    worker_command=(
        "${VIDEO_TRANSLATOR_BIN}" queue-worker
        --workspace-root "${WORKSPACE_ROOT}"
        --worker-id "${DRAIN_WORKER_ID}"
        --drain
        --stages whole
        --managed-translator-base-url "${DRAIN_ENDPOINT_BASE_URL}"
        --managed-translator-model "${TRANSLATOR_MODEL}"
    )

    ui_section "Queue worker"
    ui_command_if_verbose "Command" "${worker_command[@]}"
    set -m
    DRAIN_WORKER_LAUNCHED=1
    "${worker_command[@]}" &
    DRAIN_WORKER_PID="$!"
    DRAIN_WORKER_PGID="${DRAIN_WORKER_PID}"
    set +m
    if wait "${DRAIN_WORKER_PID}"; then
        status=0
    else
        status="$?"
    fi
    DRAIN_WORKER_PID=""
    if [ "${status}" -eq 0 ]; then
        ui_success "Whole-video queue drain finished."
    else
        ui_error "Whole-video queue worker exited with status ${status}."
    fi
    return "${status}"
}

if [ "${SPECIAL_MODE}" = "preflight" ]; then
    run_preflight_mode "$@"
    exit $?
fi
if [ "${SPECIAL_MODE}" = "queue-drain" ]; then
    run_queue_drain_mode "$@"
    exit $?
fi

common_pipeline_args() {
    printf '%s\0' \
        --workspace-root "${WORKSPACE_ROOT}" \
        --video-translator-bin "${VIDEO_TRANSLATOR_BIN}" \
        --ffmpeg "${FFMPEG}" \
        --curl "${CURL}" \
        --asr-backend "${ASR_BACKEND}" \
        --llama-server "${LLAMA_SERVER}" \
        --llama-model "${LLAMA_MODEL}" \
        --host "${LLAMA_HOST}" \
        --port "${LLAMA_PORT}" \
        --translator-model "${TRANSLATOR_MODEL}" \
        --context "${LLAMA_CONTEXT}" \
        --ngl "${LLAMA_N_GPU_LAYERS}"
    printf '%s\0' --whisper-cli "${WHISPER_CLI}" --whisper-model "${WHISPER_MODEL}"
    if [ -n "${RESUME_FLAG}" ]; then
        printf '%s\0' "${RESUME_FLAG}"
    fi
    if [ "${RETRANSLATE}" -eq 1 ]; then
        printf '%s\0' --retranslate
    fi
    if [ "${EXPORT_JA_SRT}" -eq 1 ]; then
        printf '%s\0' "--export-ja-srt"
    fi
    if [ "${KEEP_WORKSPACE_AUDIO}" -eq 1 ]; then
        printf '%s\0' "--keep-workspace-audio"
    fi
    if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
        printf '%s\0' --queue-submit --queue-mode "${QUEUE_MODE}"
        if [ -n "${TRANSLATOR_ENDPOINT_POLICY}" ]; then
            printf '%s\0' \
                --translator-endpoint-policy "${TRANSLATOR_ENDPOINT_POLICY}"
        fi
    fi
    if [ "${CONTAINMENT_OPTION_SET}" -eq 1 ]; then
        printf '%s\0' \
            --containment-policy "${CONTAINMENT_POLICY}" \
            --logical-input-path "${LOGICAL_INPUT_PATH}" \
            --permitted-library-root "${PERMITTED_LIBRARY_ROOT}" \
            --permitted-library-root-device "${PERMITTED_LIBRARY_ROOT_DEVICE}" \
            --permitted-library-root-inode "${PERMITTED_LIBRARY_ROOT_INODE}" \
            --input-device "${INPUT_DEVICE}" \
            --input-inode "${INPUT_INODE}"
    fi
    if [ "${SHOW_PERFORMANCE}" -eq 1 ]; then
        printf '%s\0' --show-performance
        if [ -n "${SHOW_PERFORMANCE_SCRIPT}" ]; then
            printf '%s\0' --show-performance-script "${SHOW_PERFORMANCE_SCRIPT}"
        fi
    fi
    if ui_enabled "${UI_PLAIN}"; then
        printf '%s\0' --plain
    fi
}

build_pipeline_command() {
    local mode="$1"
    local video="$2"
    local common_arg

    PIPELINE_COMMAND=("${PIPELINE_SCRIPT}")
    while IFS= read -r -d '' common_arg; do
        PIPELINE_COMMAND+=("${common_arg}")
    done < <(common_pipeline_args)

    case "${mode}" in
        start-and-keep)
            PIPELINE_COMMAND+=(
                --keep-server
                --server-pid-file "${BATCH_SERVER_PID_FILE}"
                --server-ownership-token "${BATCH_SERVER_OWNERSHIP_TOKEN}"
            )
            ;;
        reuse)
            PIPELINE_COMMAND+=(--no-start-server)
            ;;
        normal)
            ;;
        *)
            die "unknown batch pipeline mode: ${mode}"
            ;;
    esac

    PIPELINE_COMMAND+=("${video}")
}

discard_batch_server_ownership() {
    rm -f "${BATCH_SERVER_PID_FILE}" "${BATCH_SERVER_PID_FILE}.ownership"
}

batch_server_ownership_is_current() {
    local pid="$1"
    local record_version=""
    local record_token=""
    local record_pid=""
    local record_pgid=""
    local record_identity=""
    local record_command=""
    local seen_version=0
    local seen_token=0
    local seen_pid=0
    local seen_pgid=0
    local seen_identity=0
    local seen_command=0
    local key
    local value
    local current_pgid
    local current_identity
    local current_command
    local ownership_file="${BATCH_SERVER_PID_FILE}.ownership"

    is_safe_process_id "${pid}" || return 1
    [ -f "${ownership_file}" ] || return 1
    while IFS='=' read -r key value; do
        case "${key}" in
            version)
                [ "${seen_version}" -eq 0 ] || return 1
                seen_version=1
                record_version="${value}"
                ;;
            token)
                [ "${seen_token}" -eq 0 ] || return 1
                seen_token=1
                record_token="${value}"
                ;;
            pid)
                [ "${seen_pid}" -eq 0 ] || return 1
                seen_pid=1
                record_pid="${value}"
                ;;
            pgid)
                [ "${seen_pgid}" -eq 0 ] || return 1
                seen_pgid=1
                record_pgid="${value}"
                ;;
            identity)
                [ "${seen_identity}" -eq 0 ] || return 1
                seen_identity=1
                record_identity="${value}"
                ;;
            command)
                [ "${seen_command}" -eq 0 ] || return 1
                seen_command=1
                record_command="${value}"
                ;;
            *) return 1 ;;
        esac
    done <"${ownership_file}"

    [ "$((seen_version + seen_token + seen_pid + seen_pgid + seen_identity + seen_command))" -eq 6 ] || return 1
    [ "${record_version}" = "1" ] || return 1
    [ -n "${BATCH_SERVER_OWNERSHIP_TOKEN}" ] || return 1
    [ "${record_token}" = "${BATCH_SERVER_OWNERSHIP_TOKEN}" ] || return 1
    is_safe_process_id "${record_pid}" || return 1
    is_safe_process_id "${record_pgid}" || return 1
    [ "${pid}" = "${record_pid}" ] || return 1
    [ "${pid}" = "${record_pgid}" ] || return 1
    [ -n "${record_identity}" ] || return 1
    [ -n "${record_command}" ] || return 1

    current_pgid="$(process_group_id_for_pid "${pid}")" || return 1
    [ "${current_pgid}" = "${record_pgid}" ] || return 1
    current_identity="$(process_identity_fingerprint "${pid}")" || return 1
    [ "${current_identity}" = "${record_identity}" ] || return 1
    current_command="$(process_command_fingerprint "${pid}")" || return 1
    [ "${current_command}" = "${record_command}" ] || return 1
    return 0
}

cleanup_batch_server() {
    local pid
    if [ "${BATCH_STARTED_SERVER}" -ne 1 ] || [ "${KEEP_SERVER}" -eq 1 ]; then
        return
    fi
    if [ ! -f "${BATCH_SERVER_PID_FILE}" ]; then
        return
    fi

    pid="$(cat "${BATCH_SERVER_PID_FILE}")"
    if ! batch_server_ownership_is_current "${pid}"; then
        ui_warn "Discarding stale or unsafe batch llama.cpp ownership record."
        discard_batch_server_ownership
        return
    fi

    if ! stop_owned_process_group "${pid}" "" "batch llama.cpp server"; then
        return 1
    fi
    discard_batch_server_ownership
}

handle_batch_interrupt() {
    ui_warn "Stop requested; cleaning up the batch server."
    cleanup_batch_server
    exit 130
}

pipeline_mode_label() {
    case "$1" in
        start-and-keep)
            printf 'start shared server'
            ;;
        reuse)
            printf 'reuse shared server'
            ;;
        normal)
            printf 'single run'
            ;;
        queue-submit)
            printf 'queue submit'
            ;;
        *)
            printf '%s' "$1"
            ;;
    esac
}

print_batch_item_header() {
    local index="$1"
    local total="$2"
    local processed="$3"
    local failed="$4"
    local started_at="$5"
    local video="$6"
    local attempt="$7"
    local completed
    local percent

    completed=$((index - 1))
    if [ "${total}" -gt 0 ]; then
        percent=$((completed * 100 / total))
    else
        percent=100
    fi

    printf '\n[%d/%d %3d%% | ok %d fail %d | Elapsed %s] %s\n' \
        "${index}" "${total}" "${percent}" "${processed}" "${failed}" \
        "$(ui_elapsed "${started_at}")" "$(ui_basename "${video}")"
    ui_kv "Path" "$(ui_path "${video}")"
    if [ "${attempt}" -gt 1 ]; then
        ui_kv "Attempt" "${attempt}"
    fi
}

prompt_failure_action() {
    local reply

    if [ "${STOP_ON_ERROR}" -eq 1 ]; then
        printf 'stop'
        return
    fi
    if [ "${INTERACTIVE}" -ne 1 ] || [ ! -t 0 ]; then
        printf 'continue'
        return
    fi

    while true; do
        printf 'Action after failure: [c]ontinue, [r]etry, [s]top > '
        if ! IFS= read -r reply; then
            printf 'stop'
            return
        fi
        case "${reply:-c}" in
            c|C|continue|Continue)
                printf 'continue'
                return
                ;;
            r|R|retry|Retry)
                printf 'retry'
                return
                ;;
            s|S|stop|Stop|q|Q|quit|Quit)
                printf 'stop'
                return
                ;;
            *)
                ui_warn "Please choose c, r, or s."
                ;;
        esac
    done
}

run_single_mode() {
    local status
    local run_started_at
    local pipeline_started_at

    require_file "input MP4" "${VIDEO}"
    validate_shutdown_deadlines
    resolve_queue_policy
    validate_runtime_paths 0
    build_single_commands

    run_started_at="$(date +%s)"
    ui_title "Local Subtitle Pipeline"
    ui_kv "Input" "$(ui_path "${VIDEO}")"
    ui_kv "Workspace" "$(ui_path "${WORKSPACE_ROOT}")"
    ui_kv "Server" "$(health_url)"
    ui_kv "ASR" "${ASR_BACKEND}"
    if [ "${QUEUE_POLICY}" != "never" ]; then
        ui_kv "Queue" "${QUEUE_DECISION}"
    fi
    if [ "${DRY_RUN}" -eq 1 ]; then
        ui_kv "Mode" "dry run"
    elif [ "${QUEUE_SUBMIT}" -eq 1 ]; then
        ui_kv "Mode" "${QUEUE_DECISION}"
    elif [ "${START_SERVER}" -eq 0 ]; then
        ui_kv "Mode" "reuse existing server"
    elif [ "${KEEP_SERVER}" -eq 1 ]; then
        ui_kv "Mode" "start server and keep it running"
    else
        ui_kv "Mode" "start server if needed"
    fi

    if [ "${DRY_RUN}" -eq 1 ]; then
        ui_warn "DRY RUN: no server or translation process will be started."
        ui_section "Commands"
        if [ "${QUEUE_SUBMIT}" -ne 1 ]; then
            printf 'llama-server command:\n'
            printf '  %s\n' "$(ui_quote_command "${LLAMA_CMD[@]}")"
        fi
        printf 'video-translator command:\n'
        printf '  %s\n' "$(ui_quote_command "${PIPELINE_CMD[@]}")"
        exit 0
    fi

    mkdir -p "${WORKSPACE_ROOT}"
    trap cleanup_server EXIT
    trap handle_pipeline_interrupt INT TERM

    if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
        ui_section "Queue submit"
        ui_kv "Video" "$(ui_path "${VIDEO}")"
        ui_command_if_verbose "Command" "${PIPELINE_CMD[@]}"
        if "${PIPELINE_CMD[@]}"; then
            ui_success "Queued subtitle job"
            ui_kv "Elapsed" "$(ui_elapsed "${run_started_at}")"
            exit 0
        fi
        status="$?"
        ui_error "Queue submission failed after $(ui_elapsed "${run_started_at}") (exit ${status})"
        exit "${status}"
    fi

    ui_section "Server"
    if server_is_healthy; then
        ui_success "Using existing llama.cpp server at $(health_url)"
    else
        [ "${START_SERVER}" -eq 1 ] || die "llama.cpp server is not healthy at $(health_url)"

        mkdir -p "${WORKSPACE_ROOT}/_server-logs"
        SERVER_LOG="${WORKSPACE_ROOT}/_server-logs/llama-server-${LLAMA_PORT}.log"
        ui_info "Starting llama.cpp server"
        ui_kv "Log" "$(ui_path "${SERVER_LOG}")"
        ui_command_if_verbose "Command" "${LLAMA_CMD[@]}"
        start_owned_llama_server
        wait_for_server
    fi

    ui_section "Subtitle pipeline"
    ui_kv "Video" "$(ui_path "${VIDEO}")"
    ui_command_if_verbose "Command" "${PIPELINE_CMD[@]}"
    pipeline_started_at="$(date +%s)"
    if "${PIPELINE_CMD[@]}"; then
        ui_success "Subtitle pipeline finished in $(ui_elapsed "${pipeline_started_at}")"
        ui_kv "Elapsed" "$(ui_elapsed "${run_started_at}")"
        if [ "${SHOW_PERFORMANCE}" -eq 1 ]; then
            ui_section "Performance"
            if [ -n "${SHOW_PERFORMANCE_SCRIPT}" ]; then
                SHOW_PERFORMANCE_CMD=("${SHOW_PERFORMANCE_SCRIPT}" --workspace-root "${WORKSPACE_ROOT}")
                if [ "${UI_COLOR}" -eq 0 ]; then
                    SHOW_PERFORMANCE_CMD+=(--plain)
                fi
                if ! "${SHOW_PERFORMANCE_CMD[@]}"; then
                    ui_warn "Performance summary is unavailable."
                fi
            else
                PERFORMANCE_ARGS=(--workspace-root "${WORKSPACE_ROOT}")
                if [ "${UI_COLOR}" -eq 0 ]; then
                    PERFORMANCE_ARGS+=(--plain)
                fi
                if ! (run_performance_mode "${PERFORMANCE_ARGS[@]}"); then
                    ui_warn "Performance summary is unavailable."
                fi
            fi
        fi
    else
        status="$?"
        ui_error "Subtitle pipeline failed after $(ui_elapsed "${pipeline_started_at}") (exit ${status})"
        exit "${status}"
    fi
}

run_batch_mode() {
    local batch_started_at
    local index
    local server_already_running
    local processed
    local failed
    local video
    local attempt
    local mode
    local item_started_at
    local status
    local action
    local audio_probe_status

    require_directory "scan directory" "${ROOT_DIR}"
    validate_shutdown_deadlines

    batch_started_at="$(date +%s)"
    scan_tree
    ui_title "Local Batch Subtitle Pipeline"
    print_scan_summary

    if [ "${SCAN_ONLY}" -eq 1 ]; then
        print_pending_files
        exit 0
    fi

    if [ "${#PENDING_VIDEOS[@]}" -eq 0 ]; then
        ui_success "Nothing to do."
        exit 0
    fi

    resolve_queue_policy
    if [ "${QUEUE_POLICY}" != "never" ]; then
        ui_kv "Queue" "${QUEUE_DECISION}"
    fi

    validate_runtime_paths 1

    BATCH_SERVER_PID_FILE="${WORKSPACE_ROOT}/_batch/llama-server-${LLAMA_PORT}.pid"
    BATCH_SERVER_OWNERSHIP_TOKEN="batch-$$-${RANDOM}-${RANDOM}-$(date +%s)"

    if [ "${DRY_RUN}" -eq 1 ]; then
        ui_warn "DRY RUN: no server or translation process will be started."
        print_pending_files
        ui_section "Planned pipeline runs"

        for index in "${!PENDING_VIDEOS[@]}"; do
            if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
                build_pipeline_command normal "${PENDING_VIDEOS[$index]}"
            elif [ "${index}" -eq 0 ]; then
                build_pipeline_command start-and-keep "${PENDING_VIDEOS[$index]}"
            else
                build_pipeline_command reuse "${PENDING_VIDEOS[$index]}"
            fi
            printf 'Planned item %d/%d\n' "$((index + 1))" "${#PENDING_VIDEOS[@]}"
            ui_kv "Input" "$(ui_path "${PENDING_VIDEOS[$index]}")"
            ui_kv "Command" "$(ui_quote_command "${PIPELINE_COMMAND[@]}")"
        done
        exit 0
    fi

    mkdir -p "${WORKSPACE_ROOT}/_batch"
    discard_batch_server_ownership

    server_already_running=0
    ui_section "Shared server"
    if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
        ui_success "Queue submission mode; no shared llama.cpp server will be started."
    else
        if server_is_healthy; then
            server_already_running=1
            ui_success "Using existing llama.cpp server at $(health_url)"
        elif [ "${START_SERVER}" -eq 0 ]; then
            die "llama.cpp server is not healthy at $(health_url)"
        else
            ui_info "First pending item will start llama.cpp at $(health_url)"
        fi
    fi

    if [ "${INTERACTIVE}" -eq 1 ] && [ -t 0 ]; then
        ui_kv "Controls" "Ctrl-C stops and cleans up; failures ask continue/retry/stop"
    fi

    trap cleanup_batch_server EXIT
    trap handle_batch_interrupt INT TERM

    processed=0
    failed=0
    for index in "${!PENDING_VIDEOS[@]}"; do
        video="${PENDING_VIDEOS[$index]}"
        if [ ! -f "${video}" ]; then
            print_batch_item_header "$((index + 1))" "${#PENDING_VIDEOS[@]}" \
                "${processed}" "${failed}" "${batch_started_at}" "${video}" 1
            ui_warn "Skipping missing input MP4: $(ui_path "${video}")"
            SKIPPED_MISSING=$((SKIPPED_MISSING + 1))
            continue
        fi
        if probe_audio_stream "${video}"; then
            :
        else
            audio_probe_status="$?"
            if [ "${audio_probe_status}" -eq 1 ]; then
                print_batch_item_header "$((index + 1))" "${#PENDING_VIDEOS[@]}" \
                    "${processed}" "${failed}" "${batch_started_at}" "${video}" 1
                ui_warn "Skipping MP4 without an audio stream: $(ui_path "${video}")"
                SKIPPED_NO_AUDIO=$((SKIPPED_NO_AUDIO + 1))
                continue
            fi
        fi
        attempt=1

        while true; do
            if [ "${QUEUE_SUBMIT}" -eq 1 ]; then
                mode="queue-submit"
                build_pipeline_command normal "${video}"
            elif [ "${server_already_running}" -eq 1 ]; then
                mode="reuse"
                build_pipeline_command reuse "${video}"
            elif [ "${BATCH_STARTED_SERVER}" -eq 0 ]; then
                mode="start-and-keep"
                BATCH_STARTED_SERVER=1
                build_pipeline_command start-and-keep "${video}"
            else
                mode="reuse"
                build_pipeline_command reuse "${video}"
            fi

            print_batch_item_header "$((index + 1))" "${#PENDING_VIDEOS[@]}" \
                "${processed}" "${failed}" "${batch_started_at}" "${video}" "${attempt}"
            ui_kv "Mode" "$(pipeline_mode_label "${mode}")"
            ui_command_if_verbose "Command" "${PIPELINE_COMMAND[@]}"

            item_started_at="$(date +%s)"
            if "${PIPELINE_COMMAND[@]}"; then
                processed=$((processed + 1))
                ui_success "Item finished in $(ui_elapsed "${item_started_at}")"
                break
            else
                status="$?"
            fi

            ui_error "Failed: $(ui_path "${video}") (exit ${status}, after $(ui_elapsed "${item_started_at}"))"
            if [ "${BATCH_STARTED_SERVER}" -eq 1 ] && [ ! -s "${BATCH_SERVER_PID_FILE}" ] &&
               ! server_is_healthy; then
                die "batch could not start llama.cpp server"
            fi

            action="$(prompt_failure_action)"
            case "${action}" in
                retry)
                    attempt=$((attempt + 1))
                    ;;
                stop)
                    failed=$((failed + 1))
                    exit 1
                    ;;
                continue)
                    failed=$((failed + 1))
                    break
                    ;;
            esac
        done
    done

    ui_section "Batch summary"
    printf 'Batch complete: processed %d, failed %d, skipped %d\n' \
        "${processed}" "${failed}" \
        "$((SKIPPED_SRT + SKIPPED_MISSING + SKIPPED_NO_AUDIO))"
    if [ "${SKIPPED_MISSING}" -ne 0 ]; then
        ui_kv "Missing skipped" "${SKIPPED_MISSING}"
    fi
    if [ "${SKIPPED_NO_AUDIO}" -ne 0 ]; then
        ui_kv "No audio skipped" "${SKIPPED_NO_AUDIO}"
    fi
    ui_kv "Elapsed" "$(ui_elapsed "${batch_started_at}")"

    if [ "${failed}" -ne 0 ]; then
        exit 1
    fi
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --video)
            [ "$#" -ge 2 ] || die "--video requires a path"
            set_input_path video "$2"
            shift 2
            ;;
        --dir)
            [ "$#" -ge 2 ] || die "--dir requires a path"
            set_input_path dir "$2"
            shift 2
            ;;
        --pipeline-script)
            [ "$#" -ge 2 ] || die "--pipeline-script requires a path"
            PIPELINE_SCRIPT="$2"
            shift 2
            ;;
        --workspace-root)
            [ "$#" -ge 2 ] || die "--workspace-root requires a path"
            WORKSPACE_ROOT="$2"
            shift 2
            ;;
        --video-translator-bin)
            [ "$#" -ge 2 ] || die "--video-translator-bin requires a path"
            VIDEO_TRANSLATOR_BIN="$2"
            shift 2
            ;;
        --ffmpeg)
            [ "$#" -ge 2 ] || die "--ffmpeg requires a path"
            FFMPEG="$2"
            shift 2
            ;;
        --curl)
            [ "$#" -ge 2 ] || die "--curl requires a path"
            CURL="$2"
            shift 2
            ;;
        --asr)
            [ "$#" -ge 2 ] || die "--asr requires a value"
            set_asr_backend "$2"
            shift 2
            ;;
        --asr-backend)
            [ "$#" -ge 2 ] || die "--asr-backend requires a value"
            set_asr_backend "$2"
            shift 2
            ;;
        --whisper-cli)
            [ "$#" -ge 2 ] || die "--whisper-cli requires a path"
            WHISPER_CLI="$2"
            shift 2
            ;;
        --whisper-model)
            [ "$#" -ge 2 ] || die "--whisper-model requires a path"
            WHISPER_MODEL="$2"
            shift 2
            ;;
        --llama-server)
            [ "$#" -ge 2 ] || die "--llama-server requires a path"
            LLAMA_SERVER="$2"
            shift 2
            ;;
        --llama-model)
            [ "$#" -ge 2 ] || die "--llama-model requires a path"
            LLAMA_MODEL="$2"
            shift 2
            ;;
        --host)
            [ "$#" -ge 2 ] || die "--host requires a value"
            LLAMA_HOST="$2"
            shift 2
            ;;
        --port)
            [ "$#" -ge 2 ] || die "--port requires a value"
            LLAMA_PORT="$2"
            shift 2
            ;;
        --translator-model)
            [ "$#" -ge 2 ] || die "--translator-model requires a value"
            TRANSLATOR_MODEL="$2"
            shift 2
            ;;
        --context)
            [ "$#" -ge 2 ] || die "--context requires a value"
            LLAMA_CONTEXT="$2"
            shift 2
            ;;
        --ngl)
            [ "$#" -ge 2 ] || die "--ngl requires a value"
            LLAMA_N_GPU_LAYERS="$2"
            shift 2
            ;;
        --no-start-server)
            START_SERVER=0
            shift
            ;;
        --keep-server)
            KEEP_SERVER=1
            shift
            ;;
        --server-pid-file)
            [ "$#" -ge 2 ] || die "--server-pid-file requires a path"
            SERVER_PID_FILE="$2"
            shift 2
            ;;
        --server-ownership-token)
            [ "$#" -ge 2 ] || die "--server-ownership-token requires a value"
            SERVER_OWNERSHIP_TOKEN="$2"
            shift 2
            ;;
        --queue)
            [ "$#" -ge 2 ] || die "--queue requires a policy"
            QUEUE_POLICY="$2"
            case "${QUEUE_POLICY}" in
                never)
                    QUEUE_SUBMIT=0
                    ;;
                always)
                    QUEUE_SUBMIT=1
                    ;;
                auto)
                    QUEUE_SUBMIT=0
                    ;;
                *)
                    die "unknown queue policy: ${QUEUE_POLICY}"
                    ;;
            esac
            shift 2
            ;;
        --queue-submit)
            QUEUE_POLICY=always
            QUEUE_SUBMIT=1
            shift
            ;;
        --queue-mode)
            [ "$#" -ge 2 ] || die "--queue-mode requires a value"
            QUEUE_MODE="$2"
            shift 2
            ;;
        --translator-endpoint-policy)
            [ "$#" -ge 2 ] || die "--translator-endpoint-policy requires a value"
            TRANSLATOR_ENDPOINT_POLICY="$2"
            shift 2
            ;;
        --queue-worker-active-within-ms)
            [ "$#" -ge 2 ] || die "--queue-worker-active-within-ms requires a value"
            QUEUE_WORKER_ACTIVE_WITHIN_MS="$2"
            shift 2
            ;;
        --containment-policy)
            [ "$#" -ge 2 ] || die "--containment-policy requires a value"
            CONTAINMENT_POLICY="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --logical-input-path)
            [ "$#" -ge 2 ] || die "--logical-input-path requires a path"
            LOGICAL_INPUT_PATH="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --permitted-library-root)
            [ "$#" -ge 2 ] || die "--permitted-library-root requires a path"
            PERMITTED_LIBRARY_ROOT="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --permitted-library-root-device)
            [ "$#" -ge 2 ] || die "--permitted-library-root-device requires a value"
            PERMITTED_LIBRARY_ROOT_DEVICE="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --permitted-library-root-inode)
            [ "$#" -ge 2 ] || die "--permitted-library-root-inode requires a value"
            PERMITTED_LIBRARY_ROOT_INODE="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --input-device)
            [ "$#" -ge 2 ] || die "--input-device requires a value"
            INPUT_DEVICE="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --input-inode)
            [ "$#" -ge 2 ] || die "--input-inode requires a value"
            INPUT_INODE="$2"
            CONTAINMENT_OPTION_SET=1
            shift 2
            ;;
        --export-ja-srt)
            EXPORT_JA_SRT=1
            shift
            ;;
        --keep-workspace-audio)
            KEEP_WORKSPACE_AUDIO=1
            shift
            ;;
        --no-resume)
            RESUME_FLAG="--no-resume"
            shift
            ;;
        --retranslate)
            RETRANSLATE=1
            RESUME_FLAG="--no-resume"
            shift
            ;;
        --stop-on-error)
            STOP_ON_ERROR=1
            shift
            ;;
        --no-interactive)
            INTERACTIVE=0
            shift
            ;;
        --scan-only)
            SCAN_ONLY=1
            shift
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        --verbose)
            UI_VERBOSE=1
            shift
            ;;
        --show-performance)
            SHOW_PERFORMANCE=1
            shift
            ;;
        --show-performance-script)
            [ "$#" -ge 2 ] || die "--show-performance-script requires a path"
            SHOW_PERFORMANCE_SCRIPT="$2"
            shift 2
            ;;
        --plain)
            UI_PLAIN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            break
            ;;
        -*)
            die "unknown option: $1"
            ;;
        *)
            set_input_path positional "$1"
            shift
            ;;
    esac
done

while [ "$#" -gt 0 ]; do
    set_input_path positional "$1"
    shift
done

if [ -n "${POSITIONAL_INPUT}" ]; then
    if [ -d "${POSITIONAL_INPUT}" ]; then
        ROOT_DIR="${POSITIONAL_INPUT}"
    else
        VIDEO="${POSITIONAL_INPUT}"
    fi
fi

if [ -n "${VIDEO}" ] && [ -n "${ROOT_DIR}" ]; then
    die "use either a video file or a directory, not both"
fi

if [ "${CONTAINMENT_OPTION_SET}" -eq 1 ]; then
    [ "${QUEUE_SUBMIT}" -eq 1 ] && [ "${QUEUE_MODE}" = "whole" ] ||
        die "strict containment requires --queue-submit --queue-mode whole"
    [ -n "${VIDEO}" ] && [ -z "${ROOT_DIR}" ] ||
        die "strict containment requires one video input"
    [ "${CONTAINMENT_POLICY}" = "canonical-v1" ] ||
        die "unknown containment policy: ${CONTAINMENT_POLICY}"
    [ -n "${LOGICAL_INPUT_PATH}" ] &&
        [ -n "${PERMITTED_LIBRARY_ROOT}" ] &&
        [ -n "${PERMITTED_LIBRARY_ROOT_DEVICE}" ] &&
        [ -n "${PERMITTED_LIBRARY_ROOT_INODE}" ] &&
        [ -n "${INPUT_DEVICE}" ] &&
        [ -n "${INPUT_INODE}" ] ||
        die "strict containment requires a complete contract"
fi

if [ -n "${TRANSLATOR_ENDPOINT_POLICY}" ]; then
    [ "${QUEUE_SUBMIT}" -eq 1 ] ||
        die "--translator-endpoint-policy requires --queue-submit"
    case "${TRANSLATOR_ENDPOINT_POLICY}" in
        pinned|managed) ;;
        *) die "unknown translator endpoint policy: ${TRANSLATOR_ENDPOINT_POLICY}" ;;
    esac
fi

[ -n "${VIDEO}" ] || [ -n "${ROOT_DIR}" ] ||
    die "missing input. Use --video PATH, --dir PATH, or pass a file/folder as the final argument."

ui_init

if [ -n "${ROOT_DIR}" ]; then
    run_batch_mode
else
    run_single_mode
fi
