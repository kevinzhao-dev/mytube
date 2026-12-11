#include "cli_args.h"

#include "version.h"

#include <charconv>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace vt {
namespace {

std::filesystem::path default_workspace_root() {
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / "translate-output";
    }
    return std::filesystem::current_path() / "translate-output";
}

bool is_option(const std::string& value) {
    return value.size() >= 2 && value[0] == '-' && value[1] == '-';
}

bool is_canonical_decimal(const std::string& value) {
    if (value.empty() || (value.size() > 1 && value.front() == '0')) {
        return false;
    }
    for (const char ch : value) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

bool is_absolute_http_url(const std::string& value) {
    std::size_t authority_start = std::string::npos;
    if (value.rfind("http://", 0) == 0) {
        authority_start = 7;
    } else if (value.rfind("https://", 0) == 0) {
        authority_start = 8;
    }
    if (authority_start == std::string::npos || authority_start >= value.size()) {
        return false;
    }
    const std::size_t authority_end = value.find('/', authority_start);
    const std::size_t authority_length =
        (authority_end == std::string::npos ? value.size() : authority_end) -
        authority_start;
    return authority_length > 0 &&
           value.find_first_of(" \t\r\n", authority_start) == std::string::npos;
}

std::string require_value(const std::vector<std::string>& args,
                          std::size_t& index,
                          const std::string& option,
                          const std::string& label) {
    if (index + 1 >= args.size() || is_option(args[index + 1])) {
        throw std::invalid_argument(option + " requires " + label);
    }
    return args[++index];
}

int parse_positive_int(const std::string& value, const std::string& option) {
    std::size_t consumed = 0;
    int parsed = 0;
    try {
        parsed = std::stoi(value, &consumed);
    } catch (const std::exception&) {
        throw std::invalid_argument(option + " requires a positive integer");
    }
    if (consumed != value.size() || parsed <= 0) {
        throw std::invalid_argument(option + " requires a positive integer");
    }
    return parsed;
}

std::int64_t parse_cursor_integer(const std::string& value) {
    if (!is_canonical_decimal(value)) {
        throw std::invalid_argument("--cursor requires v1:MAX_JOB_ID:AFTER_JOB_ID");
    }
    std::int64_t parsed = 0;
    const auto result = std::from_chars(
        value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
        throw std::invalid_argument("--cursor requires v1:MAX_JOB_ID:AFTER_JOB_ID");
    }
    return parsed;
}

std::pair<std::int64_t, std::int64_t> parse_queue_status_cursor(
    const std::string& value) {
    if (value.rfind("v1:", 0) != 0) {
        throw std::invalid_argument("--cursor requires v1:MAX_JOB_ID:AFTER_JOB_ID");
    }
    const std::size_t separator = value.find(':', 3);
    if (separator == std::string::npos || value.find(':', separator + 1) != std::string::npos) {
        throw std::invalid_argument("--cursor requires v1:MAX_JOB_ID:AFTER_JOB_ID");
    }
    const std::int64_t snapshot_max_job_id =
        parse_cursor_integer(value.substr(3, separator - 3));
    const std::int64_t after_job_id =
        parse_cursor_integer(value.substr(separator + 1));
    if (after_job_id > snapshot_max_job_id) {
        throw std::invalid_argument("--cursor position exceeds its snapshot maximum");
    }
    return {snapshot_max_job_id, after_job_id};
}

std::vector<std::string> split_csv(const std::string& value) {
    std::vector<std::string> out;
    std::string current;
    for (char ch : value) {
        if (ch == ',') {
            if (!current.empty()) {
                out.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(ch);
    }
    if (!current.empty()) {
        out.push_back(current);
    }
    return out;
}

}  // namespace

std::string usage_text() {
    return std::string(project_name()) + " " + project_version() + "\n\n" +
           "Usage:\n"
           "  video-translator [run] [options] <input.mp4>\n"
           "  video-translator queue-submit [options] [--queue-mode stage|whole] <input.mp4>\n"
           "  video-translator queue-status [options]\n"
           "  video-translator queue-release-worker [options] --worker-id ID\n"
           "  video-translator queue-worker [options] [--worker-id ID] [--stages LIST]\n"
           "  video-translator queue-workers [options]\n\n"
           "Options:\n"
           "  --fixture                 Run fixture ASR/translator pipeline\n"
           "  --workspace-root <path>   Store logs/artifacts under this root\n"
           "  --queue-mode <name>       Queue mode: stage or whole (default: stage)\n"
           "  --worker-id <id>          Queue worker identifier\n"
           "  --stages <csv>            Queue stages this worker may lease\n"
           "  --once                    Queue worker handles at most one task\n"
           "  --drain                   Queue worker exits after matching work is finished\n"
           "  --json                    Emit machine-readable queue output\n"
           "  --page-size <n>           JSON queue-status jobs per page (1..100)\n"
           "  --cursor <token>          JSON queue-status continuation cursor\n"
           "  --poll-ms <n>             Queue worker poll interval (default: 1000)\n"
           "  --lease-ms <n>            Queue worker lease duration (default: 300000)\n"
           "  --max-attempts <n>        Queue task max attempts (default: 2)\n"
           "  --active-within-ms <n>    Active worker heartbeat window (default: 30000)\n"
           "  --containment-policy <name> Strict queued path policy (canonical-v1)\n"
           "  --logical-input-path <path> Indexed path used by the Web UI\n"
           "  --permitted-library-root <path> Canonical root allowed for queued output\n"
           "  --permitted-library-root-device <decimal> Captured root device identity\n"
           "  --permitted-library-root-inode <decimal> Captured root inode identity\n"
           "  --input-device <decimal>  Captured input device identity\n"
           "  --input-inode <decimal>   Captured input inode identity\n"
           "  --translator-endpoint-policy <name> Queue endpoint policy: pinned or managed\n"
           "  --managed-translator-base-url <url> Runtime URL for managed queue jobs\n"
           "  --managed-translator-model <name> Runtime model for managed queue jobs\n"
           "  --asr-backend <name>      whispercpp (default: whispercpp)\n"
           "  --ffmpeg <path>           ffmpeg executable (default: ffmpeg)\n"
           "  --whisper-cli <path>      whisper.cpp CLI executable (default: whisper-cli)\n"
           "  --whisper-model <path>    whisper.cpp ggml model path; required without --fixture\n"
           "  --curl <path>             curl executable for translator HTTP requests\n"
           "  --translator <name>       ollama or llamacpp (default: ollama)\n"
           "  --translator-model <name> local translator model name\n"
           "  --translator-base-url <url> OpenAI-compatible /v1 base URL\n"
           "  --export-ja-srt          Also export Japanese ASR transcript as video.ja.srt\n"
           "  --keep-workspace-audio   Keep audio.wav in completed workspaces\n"
           "  --resume                  Resume from valid checkpoints (default)\n"
           "  --no-resume               Recompute pipeline outputs\n"
           "  --retranslate             Recompute and replace existing subtitles after success\n"
           "  --help                    Show this help\n";
}

CliParseResult parse_cli_args(const std::vector<std::string>& args) {
    CliParseResult result;
    result.options.workspace_root = default_workspace_root();
    result.options.resume = true;
    result.worker_stages = {"whole", "audio", "asr", "translate", "export"};
    bool worker_id_set = false;
    bool containment_option_set = false;
    bool queue_status_paging_set = false;
    bool translator_endpoint_policy_set = false;
    bool managed_translator_base_url_set = false;
    bool managed_translator_model_set = false;

    std::size_t start_index = 0;
    if (!args.empty()) {
        if (args[0] == "run") {
            result.command = CliCommand::Run;
            start_index = 1;
        } else if (args[0] == "queue-submit") {
            result.command = CliCommand::QueueSubmit;
            start_index = 1;
        } else if (args[0] == "queue-status") {
            result.command = CliCommand::QueueStatus;
            start_index = 1;
        } else if (args[0] == "queue-release-worker") {
            result.command = CliCommand::QueueReleaseWorker;
            start_index = 1;
        } else if (args[0] == "queue-worker") {
            result.command = CliCommand::QueueWorker;
            start_index = 1;
        } else if (args[0] == "queue-workers") {
            result.command = CliCommand::QueueWorkers;
            start_index = 1;
        }
    }

    for (std::size_t index = start_index; index < args.size(); ++index) {
        const std::string& arg = args[index];
        if (arg == "--help") {
            result.show_help = true;
            return result;
        }
        if (arg == "--queue-mode") {
            result.queue_mode = require_value(args, index, "--queue-mode", "a queue mode");
            if (result.queue_mode != "stage" && result.queue_mode != "whole") {
                throw std::invalid_argument("unknown queue mode: " + result.queue_mode);
            }
            continue;
        }
        if (arg == "--worker-id") {
            result.worker_id = require_value(args, index, "--worker-id", "a worker ID");
            worker_id_set = true;
            continue;
        }
        if (arg == "--stages") {
            result.worker_stages =
                split_csv(require_value(args, index, "--stages", "a comma-separated stage list"));
            if (result.worker_stages.empty()) {
                throw std::invalid_argument("--stages requires at least one stage");
            }
            continue;
        }
        if (arg == "--once") {
            result.worker_once = true;
            continue;
        }
        if (arg == "--drain") {
            result.worker_drain = true;
            continue;
        }
        if (arg == "--json") {
            result.json_output = true;
            continue;
        }
        if (arg == "--page-size") {
            result.queue_status_page_size = parse_positive_int(
                require_value(args, index, "--page-size", "an integer from 1 to 100"),
                "--page-size");
            if (result.queue_status_page_size > 100) {
                throw std::invalid_argument("--page-size requires an integer from 1 to 100");
            }
            queue_status_paging_set = true;
            continue;
        }
        if (arg == "--cursor") {
            const auto [snapshot_max_job_id, after_job_id] =
                parse_queue_status_cursor(
                    require_value(args, index, "--cursor", "a continuation token"));
            result.queue_status_snapshot_max_job_id = snapshot_max_job_id;
            result.queue_status_after_job_id = after_job_id;
            queue_status_paging_set = true;
            continue;
        }
        if (arg == "--poll-ms") {
            result.worker_poll_ms = parse_positive_int(
                require_value(args, index, "--poll-ms", "a positive integer"), "--poll-ms");
            continue;
        }
        if (arg == "--lease-ms") {
            result.worker_lease_ms = parse_positive_int(
                require_value(args, index, "--lease-ms", "a positive integer"), "--lease-ms");
            continue;
        }
        if (arg == "--max-attempts") {
            result.worker_max_attempts = parse_positive_int(
                require_value(args, index, "--max-attempts", "a positive integer"),
                "--max-attempts");
            continue;
        }
        if (arg == "--active-within-ms") {
            result.worker_active_within_ms = parse_positive_int(
                require_value(args, index, "--active-within-ms", "a positive integer"),
                "--active-within-ms");
            continue;
        }
        if (arg == "--containment-policy") {
            result.containment.policy =
                require_value(args, index, "--containment-policy", "a policy");
            containment_option_set = true;
            continue;
        }
        if (arg == "--logical-input-path") {
            result.containment.logical_input_path =
                require_value(args, index, "--logical-input-path", "a path");
            containment_option_set = true;
            continue;
        }
        if (arg == "--permitted-library-root") {
            result.containment.permitted_library_root =
                require_value(args, index, "--permitted-library-root", "a path");
            containment_option_set = true;
            continue;
        }
        if (arg == "--permitted-library-root-device") {
            result.containment.permitted_library_root_device = require_value(
                args, index, "--permitted-library-root-device", "a decimal identity");
            containment_option_set = true;
            continue;
        }
        if (arg == "--permitted-library-root-inode") {
            result.containment.permitted_library_root_inode = require_value(
                args, index, "--permitted-library-root-inode", "a decimal identity");
            containment_option_set = true;
            continue;
        }
        if (arg == "--input-device") {
            result.containment.input_device =
                require_value(args, index, "--input-device", "a decimal identity");
            containment_option_set = true;
            continue;
        }
        if (arg == "--input-inode") {
            result.containment.input_inode =
                require_value(args, index, "--input-inode", "a decimal identity");
            containment_option_set = true;
            continue;
        }
        if (arg == "--translator-endpoint-policy") {
            const std::string policy = require_value(
                args, index, "--translator-endpoint-policy", "pinned or managed");
            if (policy == "pinned") {
                result.translator_endpoint_policy = TranslatorEndpointPolicy::Pinned;
            } else if (policy == "managed") {
                result.translator_endpoint_policy = TranslatorEndpointPolicy::Managed;
            } else {
                throw std::invalid_argument(
                    "unknown translator endpoint policy: " + policy);
            }
            translator_endpoint_policy_set = true;
            continue;
        }
        if (arg == "--managed-translator-base-url") {
            result.managed_translator_base_url = require_value(
                args, index, "--managed-translator-base-url", "an absolute HTTP URL");
            managed_translator_base_url_set = true;
            continue;
        }
        if (arg == "--managed-translator-model") {
            result.managed_translator_model = require_value(
                args, index, "--managed-translator-model", "a model name");
            managed_translator_model_set = true;
            continue;
        }
        if (arg == "--fixture") {
            result.options.fixture = true;
            continue;
        }
        if (arg == "--resume") {
            result.options.resume = true;
            continue;
        }
        if (arg == "--no-resume") {
            result.options.resume = false;
            continue;
        }
        if (arg == "--retranslate") {
            result.options.retranslate = true;
            result.options.resume = false;
            continue;
        }
        if (arg == "--export-ja-srt") {
            result.options.export_ja_srt = true;
            continue;
        }
        if (arg == "--keep-workspace-audio") {
            result.options.cleanup_completed_audio = false;
            continue;
        }
        if (arg == "--asr-backend") {
            const std::string backend = require_value(args, index, "--asr-backend", "a backend");
            if (backend != "whispercpp") {
                throw std::invalid_argument("unknown ASR backend: " + backend);
            }
            result.options.asr_backend = AsrBackend::WhisperCpp;
            continue;
        }
        if (arg == "--workspace-root") {
            result.options.workspace_root =
                require_value(args, index, "--workspace-root", "a path");
            continue;
        }
        if (arg == "--ffmpeg") {
            result.options.ffmpeg_executable =
                require_value(args, index, "--ffmpeg", "a path");
            continue;
        }
        if (arg == "--whisper-cli") {
            result.options.whisper_executable =
                require_value(args, index, "--whisper-cli", "a path");
            continue;
        }
        if (arg == "--whisper-model") {
            result.options.whisper_model =
                require_value(args, index, "--whisper-model", "a path");
            continue;
        }
        if (arg == "--curl") {
            result.options.curl_executable =
                require_value(args, index, "--curl", "a path");
            continue;
        }
        if (arg == "--translator") {
            const std::string provider =
                require_value(args, index, "--translator", "a provider");
            if (provider == "ollama") {
                result.options.translator_endpoint =
                    plan_ollama_translator(result.options.translator_endpoint.model);
            } else if (provider == "llamacpp") {
                result.options.translator_endpoint =
                    plan_llamacpp_translator(result.options.translator_endpoint.model);
            } else {
                throw std::invalid_argument("unknown translator provider: " + provider);
            }
            continue;
        }
        if (arg == "--translator-model") {
            const std::string model =
                require_value(args, index, "--translator-model", "a model name");
            if (result.options.translator_endpoint.provider == TranslatorProvider::Ollama) {
                result.options.translator_endpoint = plan_ollama_translator(model);
            } else {
                result.options.translator_endpoint = plan_llamacpp_translator(model);
            }
            continue;
        }
        if (arg == "--translator-base-url") {
            result.options.translator_endpoint.base_url =
                require_value(args, index, "--translator-base-url", "a URL");
            continue;
        }
        if (is_option(arg)) {
            throw std::invalid_argument("unknown option: " + arg);
        }
        if (!result.options.input_path.empty()) {
            throw std::invalid_argument("only one input mp4 may be provided");
        }
        result.options.input_path = arg;
    }

    if ((result.command == CliCommand::Run || result.command == CliCommand::QueueSubmit) &&
        result.options.input_path.empty()) {
        throw std::invalid_argument("missing input mp4");
    }
    if (result.command == CliCommand::QueueStatus ||
        result.command == CliCommand::QueueReleaseWorker ||
        result.command == CliCommand::QueueWorker || result.command == CliCommand::QueueWorkers) {
        if (!result.options.input_path.empty()) {
            throw std::invalid_argument("queue command does not accept an input mp4");
        }
    }
    if (result.json_output && result.command != CliCommand::QueueStatus &&
        result.command != CliCommand::QueueReleaseWorker) {
        throw std::invalid_argument("--json is only valid for machine-readable queue commands");
    }
    if (queue_status_paging_set &&
        (result.command != CliCommand::QueueStatus || !result.json_output)) {
        throw std::invalid_argument(
            "--page-size and --cursor require queue-status --json");
    }
    if (result.worker_drain && result.command != CliCommand::QueueWorker) {
        throw std::invalid_argument("--drain is only valid for queue-worker");
    }
    if (result.worker_drain && result.worker_once) {
        throw std::invalid_argument("--drain cannot be combined with --once");
    }
    if (result.command == CliCommand::QueueReleaseWorker && !worker_id_set) {
        throw std::invalid_argument("queue-release-worker requires --worker-id");
    }
    if (containment_option_set) {
        if (result.command != CliCommand::QueueSubmit || result.queue_mode != "whole") {
            throw std::invalid_argument(
                "strict containment is only valid for whole queue submissions");
        }
        if (!result.containment.complete()) {
            throw std::invalid_argument("strict containment requires a complete contract");
        }
        if (result.containment.policy != kCanonicalContainmentPolicy) {
            throw std::invalid_argument(
                "unknown containment policy: " + result.containment.policy);
        }
        if (!std::filesystem::path(result.containment.logical_input_path).is_absolute() ||
            !std::filesystem::path(result.containment.permitted_library_root).is_absolute() ||
            !result.options.input_path.is_absolute()) {
            throw std::invalid_argument("strict containment paths must be absolute");
        }
        for (const std::string* identity : {
                 &result.containment.permitted_library_root_device,
                 &result.containment.permitted_library_root_inode,
                 &result.containment.input_device,
                 &result.containment.input_inode}) {
            if (!is_canonical_decimal(*identity)) {
                throw std::invalid_argument(
                    "strict containment identities must be canonical decimal strings");
            }
        }
    }
    if (translator_endpoint_policy_set) {
        if (result.command != CliCommand::QueueSubmit) {
            throw std::invalid_argument(
                "--translator-endpoint-policy is only valid for queue-submit");
        }
        if (result.translator_endpoint_policy == TranslatorEndpointPolicy::Managed &&
            result.options.translator_endpoint.provider != TranslatorProvider::LlamaCpp) {
            throw std::invalid_argument(
                "managed translator endpoint policy requires llamacpp");
        }
    }
    if (managed_translator_base_url_set || managed_translator_model_set) {
        if (result.command != CliCommand::QueueWorker) {
            throw std::invalid_argument(
                "managed translator overrides are only valid for queue-worker");
        }
        if (!managed_translator_base_url_set || !managed_translator_model_set) {
            throw std::invalid_argument(
                "managed translator overrides require both base URL and model");
        }
        if (!is_absolute_http_url(*result.managed_translator_base_url)) {
            throw std::invalid_argument(
                "--managed-translator-base-url requires an absolute HTTP URL");
        }
        if (result.managed_translator_model->empty()) {
            throw std::invalid_argument(
                "--managed-translator-model requires a model name");
        }
    }
    return result;
}

}  // namespace vt
