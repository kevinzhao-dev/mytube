#include "cli_args.h"
#include "atomic_write.h"
#include "job_db.h"
#include "pipeline.h"
#include "process_runner.h"
#include "queue_containment.h"
#include "queue_db.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

volatile std::sig_atomic_t termination_signal = 0;

extern "C" void record_termination_signal(int signal_number) {
    termination_signal = signal_number;
}

void install_termination_handlers() {
    struct sigaction action {};
    action.sa_handler = record_termination_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, nullptr) != 0 ||
        sigaction(SIGTERM, &action, nullptr) != 0) {
        throw std::runtime_error("cannot install termination signal handlers");
    }
}

bool termination_requested() {
    return termination_signal != 0;
}

int termination_exit_code() {
    return 128 + static_cast<int>(termination_signal);
}

std::filesystem::path queue_db_path(const std::filesystem::path& workspace_root) {
    return workspace_root / "_queue" / "queue.sqlite";
}

class TaskLeaseRenewal {
public:
    TaskLeaseRenewal(std::filesystem::path database_path,
                     std::int64_t task_id,
                     std::string worker_id,
                     std::int64_t lease_generation,
                     std::vector<std::string> worker_stages,
                     std::int64_t lease_ms)
        : database_path_(std::move(database_path)),
          task_id_(task_id),
          worker_id_(std::move(worker_id)),
          lease_generation_(lease_generation),
          worker_stages_(std::move(worker_stages)),
          lease_ms_(lease_ms),
          renewal_interval_(std::max<std::int64_t>(
              1, std::min<std::int64_t>(lease_ms / 3, 10000))) {
        thread_ = std::thread([this] { run(); });
    }

    TaskLeaseRenewal(const TaskLeaseRenewal&) = delete;
    TaskLeaseRenewal& operator=(const TaskLeaseRenewal&) = delete;

    ~TaskLeaseRenewal() {
        stop();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool lost() const {
        return lost_.load();
    }

private:
    void run() noexcept {
        try {
            vt::QueueDb queue = vt::QueueDb::open(database_path_);
            queue.initialize();
            std::unique_lock<std::mutex> lock(mutex_);
            while (!stopping_) {
                if (condition_.wait_for(
                        lock,
                        renewal_interval_,
                        [this] { return stopping_; })) {
                    return;
                }
                lock.unlock();
                const bool renewed =
                    queue.renew_task_lease(
                        task_id_, worker_id_, lease_generation_, lease_ms_);
                if (renewed) {
                    queue.record_worker_heartbeat(worker_id_, worker_stages_);
                }
                lock.lock();
                if (!renewed) {
                    lost_.store(true);
                    return;
                }
            }
        } catch (...) {
            lost_.store(true);
        }
    }

    std::filesystem::path database_path_;
    std::int64_t task_id_;
    std::string worker_id_;
    std::int64_t lease_generation_;
    std::vector<std::string> worker_stages_;
    std::int64_t lease_ms_;
    std::chrono::milliseconds renewal_interval_;
    std::atomic<bool> lost_{false};
    std::mutex mutex_;
    std::condition_variable condition_;
    bool stopping_ = false;
    std::thread thread_;
};

std::string escape_json_string(const std::string& value) {
    std::ostringstream out;
    for (unsigned char ch : value) {
        switch (ch) {
            case '"':
                out << "\\\"";
                break;
            case '\\':
                out << "\\\\";
                break;
            case '\n':
                out << "\\n";
                break;
            case '\r':
                out << "\\r";
                break;
            case '\t':
                out << "\\t";
                break;
            default:
                if (ch < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(ch) << std::dec;
                } else {
                    out << static_cast<char>(ch);
                }
                break;
        }
    }
    return out.str();
}

std::string asr_backend_name(vt::AsrBackend backend) {
    switch (backend) {
        case vt::AsrBackend::WhisperCpp:
            return "whispercpp";
    }
    return "whispercpp";
}

std::string translator_provider_name(vt::TranslatorProvider provider) {
    switch (provider) {
        case vt::TranslatorProvider::Ollama:
            return "ollama";
        case vt::TranslatorProvider::LlamaCpp:
            return "llamacpp";
    }
    return "ollama";
}

std::string translator_endpoint_policy_name(vt::TranslatorEndpointPolicy policy) {
    switch (policy) {
        case vt::TranslatorEndpointPolicy::Pinned:
            return "pinned";
        case vt::TranslatorEndpointPolicy::Managed:
            return "managed";
    }
    return "pinned";
}

std::string run_options_json(const vt::RunOptions& options,
                             vt::TranslatorEndpointPolicy endpoint_policy) {
    return "{"
           "\"fixture\":" +
           std::string(options.fixture ? "true" : "false") +
           ",\"resume\":" + std::string(options.resume ? "true" : "false") +
           (options.retranslate ? ",\"retranslate\":true" : "") +
           ",\"export_ja_srt\":" + std::string(options.export_ja_srt ? "true" : "false") +
           ",\"cleanup_completed_audio\":" +
           std::string(options.cleanup_completed_audio ? "true" : "false") +
           ",\"asr_backend\":\"" + asr_backend_name(options.asr_backend) + "\"" +
           ",\"ffmpeg\":\"" + escape_json_string(options.ffmpeg_executable.string()) + "\"" +
           ",\"curl\":\"" + escape_json_string(options.curl_executable.string()) + "\"" +
           ",\"whisper_cli\":\"" + escape_json_string(options.whisper_executable.string()) + "\"" +
           ",\"whisper_model\":\"" + escape_json_string(options.whisper_model.string()) + "\"" +
           ",\"translator_provider\":\"" +
           translator_provider_name(options.translator_endpoint.provider) + "\"" +
           ",\"translator_model\":\"" +
           escape_json_string(options.translator_endpoint.model) + "\"" +
           ",\"translator_base_url\":\"" +
           escape_json_string(options.translator_endpoint.base_url) + "\"" +
           ",\"translator_endpoint_policy\":\"" +
           translator_endpoint_policy_name(endpoint_policy) + "\"" +
           "}";
}

bool json_bool_value(const std::string& body, const std::string& name, bool fallback) {
    const std::string needle = "\"" + name + "\":";
    const std::size_t index = body.find(needle);
    if (index == std::string::npos) {
        return fallback;
    }
    const std::size_t value = index + needle.size();
    if (body.compare(value, 4, "true") == 0) {
        return true;
    }
    if (body.compare(value, 5, "false") == 0) {
        return false;
    }
    return fallback;
}

std::optional<std::string> json_string_value(const std::string& body, const std::string& name) {
    const std::string needle = "\"" + name + "\":";
    std::size_t index = body.find(needle);
    if (index == std::string::npos) {
        return std::nullopt;
    }
    index += needle.size();
    while (index < body.size() && body[index] == ' ') {
        ++index;
    }
    if (index >= body.size() || body[index] != '"') {
        return std::nullopt;
    }
    ++index;

    std::string out;
    while (index < body.size()) {
        const char ch = body[index++];
        if (ch == '"') {
            return out;
        }
        if (ch != '\\' || index >= body.size()) {
            out.push_back(ch);
            continue;
        }

        const char escaped = body[index++];
        switch (escaped) {
            case '"':
            case '\\':
                out.push_back(escaped);
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            default:
                out.push_back(escaped);
                break;
        }
    }
    return std::nullopt;
}

std::string json_string_value_or(const std::string& body,
                                 const std::string& name,
                                 const std::string& fallback) {
    if (const std::optional<std::string> value = json_string_value(body, name)) {
        return *value;
    }
    return fallback;
}

std::optional<int> managed_loopback_port(const std::string& base_url) {
    const std::size_t scheme_end = base_url.find("://");
    if (scheme_end == std::string::npos ||
        (base_url.compare(0, scheme_end, "http") != 0 &&
         base_url.compare(0, scheme_end, "https") != 0)) {
        return std::nullopt;
    }
    const std::size_t authority_start = scheme_end + 3;
    const std::size_t authority_end = base_url.find_first_of("/?#", authority_start);
    const std::string authority = base_url.substr(
        authority_start,
        (authority_end == std::string::npos ? base_url.size() : authority_end) -
            authority_start);

    std::string host;
    std::string port_text;
    if (authority.rfind("[::1]:", 0) == 0) {
        host = "::1";
        port_text = authority.substr(6);
    } else {
        const std::size_t separator = authority.rfind(':');
        if (separator == std::string::npos) {
            return std::nullopt;
        }
        host = authority.substr(0, separator);
        port_text = authority.substr(separator + 1);
    }
    if (host != "127.0.0.1" && host != "localhost" && host != "::1") {
        return std::nullopt;
    }

    int port = 0;
    const auto result = std::from_chars(
        port_text.data(), port_text.data() + port_text.size(), port);
    if (port_text.empty() || result.ec != std::errc{} ||
        result.ptr != port_text.data() + port_text.size() || port < 1 || port > 65535) {
        return std::nullopt;
    }
    return port;
}

vt::TranslatorEndpointPolicy effective_endpoint_policy(const vt::QueueJob& job) {
    if (const std::optional<std::string> saved =
            json_string_value(job.options_json, "translator_endpoint_policy")) {
        if (*saved == "pinned") {
            return vt::TranslatorEndpointPolicy::Pinned;
        }
        if (*saved == "managed") {
            return vt::TranslatorEndpointPolicy::Managed;
        }
        throw std::invalid_argument(
            "unsupported queued translator endpoint policy: " + *saved);
    }

    const std::string provider =
        json_string_value_or(job.options_json, "translator_provider", "ollama");
    const std::string base_url =
        json_string_value_or(job.options_json, "translator_base_url", "");
    const std::optional<int> port = managed_loopback_port(base_url);
    if (provider == "llamacpp" && job.mode == "whole" &&
        job.containment.policy == vt::kCanonicalContainmentPolicy &&
        port.has_value() && *port >= 18080 && *port <= 18089) {
        return vt::TranslatorEndpointPolicy::Managed;
    }
    return vt::TranslatorEndpointPolicy::Pinned;
}

void apply_managed_endpoint_override(
    const vt::CliParseResult& parsed,
    vt::TranslatorEndpointPolicy policy,
    vt::RunOptions& options) {
    if (policy != vt::TranslatorEndpointPolicy::Managed ||
        !parsed.managed_translator_base_url.has_value()) {
        return;
    }
    // Managed jobs follow the runtime-selected route, which may serve the
    // translation under a different model name than the one queued.
    options.translator_endpoint.base_url = *parsed.managed_translator_base_url;
    options.translator_endpoint.model = *parsed.managed_translator_model;
}

vt::RunOptions options_for_queue_job(const vt::CliParseResult& parsed,
                                     const vt::QueueJob& job) {
    vt::RunOptions options = parsed.options;
    options.input_path = job.input_path;
    options.workspace_root = job.workspace_root;
    options.fixture = json_bool_value(job.options_json, "fixture", options.fixture);
    options.resume = json_bool_value(job.options_json, "resume", options.resume);
    options.retranslate = json_bool_value(job.options_json, "retranslate", false);
    if (options.retranslate) options.resume = false;
    options.export_ja_srt =
        json_bool_value(job.options_json, "export_ja_srt", options.export_ja_srt);
    options.cleanup_completed_audio = json_bool_value(
        job.options_json, "cleanup_completed_audio", options.cleanup_completed_audio);
    const std::string asr_backend =
        json_string_value_or(job.options_json, "asr_backend", "whispercpp");
    if (asr_backend != "whispercpp") {
        throw std::invalid_argument("unsupported queued ASR backend: " + asr_backend);
    }
    options.asr_backend = vt::AsrBackend::WhisperCpp;

    options.ffmpeg_executable =
        json_string_value_or(job.options_json, "ffmpeg", options.ffmpeg_executable.string());
    options.curl_executable =
        json_string_value_or(job.options_json, "curl", options.curl_executable.string());
    options.whisper_executable = json_string_value_or(
        job.options_json, "whisper_cli", options.whisper_executable.string());
    options.whisper_model =
        json_string_value_or(job.options_json, "whisper_model", options.whisper_model.string());

    const std::string provider = json_string_value_or(
        job.options_json, "translator_provider",
        translator_provider_name(options.translator_endpoint.provider));
    const std::string model =
        json_string_value_or(job.options_json, "translator_model", options.translator_endpoint.model);
    if (provider == "llamacpp") {
        options.translator_endpoint = vt::plan_llamacpp_translator(model);
    } else {
        options.translator_endpoint = vt::plan_ollama_translator(model);
    }
    options.translator_endpoint.base_url = json_string_value_or(
        job.options_json, "translator_base_url", options.translator_endpoint.base_url);
    apply_managed_endpoint_override(parsed, effective_endpoint_policy(job), options);
    return options;
}

int run_direct(const vt::CliParseResult& parsed) {
    vt::RunResult result = vt::run_pipeline(parsed.options);
    std::cout << "wrote " << result.plan.zh_srt_path << "\n";
    if (parsed.options.export_ja_srt) {
        std::cout << "wrote " << result.plan.ja_srt_path << "\n";
    }
    std::cout << "workspace " << result.plan.workspace_dir << "\n";
    return 0;
}

int queue_submit(const vt::CliParseResult& parsed) {
    vt::validate_queue_containment(
        parsed.containment, parsed.options.input_path);
    vt::QueueDb queue = vt::QueueDb::open(queue_db_path(parsed.options.workspace_root));
    queue.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = parsed.options.input_path.string();
    spec.workspace_root = parsed.options.workspace_root.string();
    spec.mode = parsed.queue_mode;
    spec.options_json = run_options_json(
        parsed.options, parsed.translator_endpoint_policy);
    spec.containment = parsed.containment;

    vt::QueueJob job = queue.enqueue_job(spec);
    std::cout << "queued job " << job.id << " " << job.status << " " << job.input_path << "\n";
    return 0;
}

int queue_status(const vt::CliParseResult& parsed) {
    vt::QueueDb queue = vt::QueueDb::open(queue_db_path(parsed.options.workspace_root));
    queue.initialize();

    if (parsed.json_output) {
        std::optional<vt::QueueStatusCursor> cursor;
        if (parsed.queue_status_snapshot_max_job_id.has_value()) {
            cursor = vt::QueueStatusCursor{
                *parsed.queue_status_snapshot_max_job_id,
                *parsed.queue_status_after_job_id,
            };
        }
        const vt::QueueStatusPage page = queue.web_status_page(
            static_cast<std::size_t>(parsed.queue_status_page_size), cursor);
        std::cout << "{\"jobs\":[";
        for (std::size_t job_index = 0; job_index < page.entries.size(); ++job_index) {
            const vt::QueueStatusEntry& entry = page.entries[job_index];
            const vt::QueueJob& job = entry.job;
            if (job_index != 0) {
                std::cout << ',';
            }
            const std::string& display_input_path =
                job.containment.enabled()
                    ? job.containment.logical_input_path
                    : job.input_path;
            std::cout << "{\"id\":" << job.id << ",\"inputPath\":\""
                      << escape_json_string(display_input_path)
                      << "\",\"canonicalInputPath\":\""
                      << escape_json_string(job.input_path)
                      << "\",\"containmentPolicy\":\""
                      << escape_json_string(job.containment.policy)
                      << "\",\"translatorEndpointPolicy\":\""
                      << translator_endpoint_policy_name(
                             effective_endpoint_policy(job))
                      << "\",\"workspaceRoot\":\""
                      << escape_json_string(job.workspace_root) << "\",\"mode\":\""
                      << escape_json_string(job.mode) << "\",\"status\":\""
                      << escape_json_string(job.status) << "\",\"disposition\":\""
                      << escape_json_string(job.disposition) << "\",\"tasks\":[";

            const std::vector<vt::QueueTask>& tasks = entry.tasks;
            for (std::size_t task_index = 0; task_index < tasks.size(); ++task_index) {
                const vt::QueueTask& task = tasks[task_index];
                if (task_index != 0) {
                    std::cout << ',';
                }
                std::cout << "{\"id\":" << task.id << ",\"jobId\":" << task.job_id
                          << ",\"stage\":\"" << escape_json_string(task.stage)
                          << "\",\"status\":\"" << escape_json_string(task.status)
                          << "\",\"workerId\":\"" << escape_json_string(task.worker_id)
                          << "\",\"attempt\":" << task.attempt
                          << ",\"availableAtMs\":" << task.available_at_ms
                          << ",\"leasedUntilMs\":" << task.leased_until_ms
                          << ",\"leaseGeneration\":" << task.lease_generation
                          << ",\"error\":\"" << escape_json_string(task.error) << "\"}";
            }
            std::cout << "]}";
        }
        std::cout << "],\"nextCursor\":";
        if (page.next_cursor.has_value()) {
            std::cout << "\"v1:" << page.next_cursor->snapshot_max_job_id << ':'
                      << page.next_cursor->after_job_id << "\"";
        } else {
            std::cout << "null";
        }
        std::cout << "}\n";
        return 0;
    }

    const std::vector<vt::QueueJob> jobs = queue.jobs();
    for (const vt::QueueJob& job : jobs) {
        const std::string& display_input_path =
            job.containment.enabled()
                ? job.containment.logical_input_path
                : job.input_path;
        std::cout << job.id << "\t" << job.status << "\t" << job.mode << "\t"
                  << translator_endpoint_policy_name(
                         effective_endpoint_policy(job)) << "\t"
                  << display_input_path << "\n";
    }
    return 0;
}

int queue_release_worker(const vt::CliParseResult& parsed) {
    vt::QueueDb queue = vt::QueueDb::open(queue_db_path(parsed.options.workspace_root));
    queue.initialize();

    const std::size_t released = queue.release_tasks_for_worker(parsed.worker_id);
    if (parsed.json_output) {
        std::cout << "{\"released\":" << released << "}\n";
    } else {
        std::cout << "released_tasks " << released << "\n";
    }
    return 0;
}

int queue_workers(const vt::CliParseResult& parsed) {
    vt::QueueDb queue = vt::QueueDb::open(queue_db_path(parsed.options.workspace_root));
    queue.initialize();

    std::vector<vt::QueueWorker> workers =
        queue.active_workers(parsed.worker_active_within_ms);
    std::cout << "active_workers " << workers.size() << "\n";
    for (const vt::QueueWorker& worker : workers) {
        std::cout << worker.worker_id << "\t" << worker.stages << "\t"
                  << worker.heartbeat_at_ms << "\n";
    }
    return 0;
}

enum class QueueTaskOutcome { Completed, Skipped };

struct QueueTaskResult {
    QueueTaskOutcome outcome = QueueTaskOutcome::Completed;
    bool terminal_transitioned = false;
};

struct QueueTaskAttempt {
    vt::QueueContainmentHandle containment_handle;
    vt::RunOptions options;
    vt::QueueContainmentContract containment;
    vt::PathPlan canonical_plan;
    vt::PathPlan attempt_plan;
    std::filesystem::path attempt_root;
};

enum class AttemptPublishOutcome { Published, SubtitleExists, OwnershipLost };

void garbage_collect_older_attempt_generations(
    const std::filesystem::path& attempts_root,
    const vt::QueueTask& task) {
    if (!std::filesystem::is_directory(attempts_root)) {
        return;
    }

    const std::string prefix =
        "task-" + std::to_string(task.id) + "-lease-";
    std::vector<std::filesystem::path> abandoned;
    for (const auto& entry : std::filesystem::directory_iterator(attempts_root)) {
        if (!entry.is_directory()) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.compare(0, prefix.size(), prefix) != 0) {
            continue;
        }
        const std::string generation_text = name.substr(prefix.size());
        std::int64_t generation = 0;
        const auto parsed = std::from_chars(
            generation_text.data(),
            generation_text.data() + generation_text.size(),
            generation);
        if (parsed.ec == std::errc{} &&
            parsed.ptr == generation_text.data() + generation_text.size() &&
            generation < task.lease_generation) {
            abandoned.push_back(entry.path());
        }
    }

    for (const std::filesystem::path& path : abandoned) {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        if (error) {
            throw std::filesystem::filesystem_error(
                "cannot remove abandoned queue attempt", path, error);
        }
    }
}

bool checkpoint_record_matches(vt::JobDb& db,
                               const std::string& name,
                               const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) {
        return false;
    }
    const std::optional<vt::ArtifactRecord> artifact = db.artifact(name);
    if (!artifact.has_value() || artifact->path != path.string()) {
        return false;
    }
    try {
        return artifact->content_hash == vt::file_content_hash(path);
    } catch (const std::exception&) {
        return false;
    }
}

void link_or_copy_checkpoint(const std::filesystem::path& source,
                             const std::filesystem::path& target) {
    std::filesystem::create_directories(target.parent_path());
    std::error_code remove_error;
    std::filesystem::remove(target, remove_error);
    if (remove_error) {
        throw std::filesystem::filesystem_error(
            "cannot replace private attempt checkpoint", target, remove_error);
    }

    std::error_code link_error;
    std::filesystem::create_hard_link(source, target, link_error);
    if (link_error) {
        vt::atomic_copy_file(source, target);
    }
}

void seed_attempt_checkpoints(const vt::PathPlan& canonical_plan,
                              const vt::PathPlan& attempt_plan,
                              bool resume) {
    if (!std::filesystem::is_regular_file(canonical_plan.job_db_path)) {
        return;
    }

    vt::atomic_copy_file(canonical_plan.job_db_path, attempt_plan.job_db_path);
    vt::JobDb canonical_db = vt::JobDb::open(canonical_plan.job_db_path);

    const std::filesystem::path canonical_audio =
        canonical_plan.workspace_dir / "audio.wav";
    if (canonical_db.stage_status("audio") == vt::StageStatus::Succeeded &&
        checkpoint_record_matches(canonical_db, "audio.wav", canonical_audio)) {
        const std::filesystem::path attempt_audio =
            attempt_plan.workspace_dir / "audio.wav";
        if (resume) {
            link_or_copy_checkpoint(canonical_audio, attempt_audio);
        } else {
            vt::atomic_copy_file(canonical_audio, attempt_audio);
        }
    }

    const std::filesystem::path canonical_asr =
        canonical_plan.workspace_dir / "artifacts" / "asr.ja.jsonl";
    if (checkpoint_record_matches(canonical_db, "asr.ja.jsonl", canonical_asr)) {
        link_or_copy_checkpoint(
            canonical_asr,
            attempt_plan.workspace_dir / "artifacts" / "asr.ja.jsonl");
    }

    const std::filesystem::path canonical_translated =
        canonical_plan.workspace_dir / "artifacts" /
        "translated.zh-TW.jsonl";
    if (checkpoint_record_matches(
            canonical_db, "translated.zh-TW.jsonl", canonical_translated)) {
        link_or_copy_checkpoint(
            canonical_translated,
            attempt_plan.workspace_dir / "artifacts" /
                "translated.zh-TW.jsonl");
    }
}

class AttemptRootCleanup {
public:
    explicit AttemptRootCleanup(std::filesystem::path root)
        : root_(std::move(root)) {}

    AttemptRootCleanup(const AttemptRootCleanup&) = delete;
    AttemptRootCleanup& operator=(const AttemptRootCleanup&) = delete;

    ~AttemptRootCleanup() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
        if (error) {
            std::cerr << "warning: cannot remove queue attempt "
                      << root_.string() << ": " << error.message() << "\n";
            return;
        }
        std::filesystem::remove(root_.parent_path(), error);
    }

private:
    std::filesystem::path root_;
};

void reset_current_attempt_workspace(const QueueTaskAttempt& attempt) {
    std::error_code error;
    std::filesystem::remove_all(attempt.attempt_plan.workspace_dir, error);
    if (error) {
        throw std::filesystem::filesystem_error(
            "cannot reset current queue attempt workspace",
            attempt.attempt_plan.workspace_dir,
            error);
    }
    std::filesystem::remove_all(
        attempt.options.zh_srt_path_override.parent_path(), error);
    if (error) {
        throw std::filesystem::filesystem_error(
            "cannot reset current queue attempt outputs",
            attempt.options.zh_srt_path_override.parent_path(),
            error);
    }
}

void rebase_artifact(vt::JobDb& db,
                     const std::string& name,
                     const std::filesystem::path& path) {
    const std::optional<vt::ArtifactRecord> artifact = db.artifact(name);
    if (artifact.has_value()) {
        db.record_artifact(name, path.string(), artifact->content_hash);
    }
}

void rebase_checkpoint_artifacts(const vt::PathPlan& plan) {
    if (!std::filesystem::is_regular_file(plan.job_db_path)) {
        return;
    }
    vt::JobDb db = vt::JobDb::open(plan.job_db_path);
    db.initialize();
    rebase_artifact(db, "audio.wav", plan.workspace_dir / "audio.wav");
    rebase_artifact(db, "asr.ja.jsonl",
                    plan.workspace_dir / "artifacts" / "asr.ja.jsonl");
    rebase_artifact(db, "translated.zh-TW.jsonl",
                    plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl");
    rebase_artifact(db, "zh-TW.srt", plan.zh_srt_path);
    rebase_artifact(db, "ja.srt", plan.ja_srt_path);
}

QueueTaskAttempt prepare_queue_task_attempt(const vt::CliParseResult& parsed,
                                            const vt::QueueJob& job,
                                            const vt::QueueTask& task,
                                            vt::QueueContainmentHandle containment_handle) {
    QueueTaskAttempt attempt;
    attempt.containment_handle = std::move(containment_handle);
    attempt.options = options_for_queue_job(parsed, job);
    attempt.options.input_file_descriptor = attempt.containment_handle.input_fd();
    attempt.containment = job.containment;
    attempt.canonical_plan = vt::create_path_plan(
        attempt.options.input_path,
        attempt.options.workspace_root,
        attempt.options.input_file_descriptor);
    attempt.attempt_root =
        attempt.options.workspace_root / "_attempts" /
        ("task-" + std::to_string(task.id) + "-lease-" +
         std::to_string(task.lease_generation));
    attempt.options.workspace_root = attempt.attempt_root;
    const std::filesystem::path output_dir = attempt.attempt_root / "_outputs";
    attempt.options.zh_srt_path_override =
        output_dir / attempt.canonical_plan.zh_srt_path.filename();
    attempt.options.ja_srt_path_override =
        output_dir / attempt.canonical_plan.ja_srt_path.filename();
    attempt.attempt_plan = vt::create_path_plan(
        attempt.options.input_path,
        attempt.options.workspace_root,
        attempt.options.input_file_descriptor);
    attempt.attempt_plan.zh_srt_path = attempt.options.zh_srt_path_override;
    attempt.attempt_plan.ja_srt_path = attempt.options.ja_srt_path_override;

    try {
        garbage_collect_older_attempt_generations(
            attempt.attempt_root.parent_path(), task);
        reset_current_attempt_workspace(attempt);
        seed_attempt_checkpoints(
            attempt.canonical_plan,
            attempt.attempt_plan,
            attempt.options.resume);
        rebase_checkpoint_artifacts(attempt.attempt_plan);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(attempt.attempt_root, ignored);
        throw;
    }
    return attempt;
}

struct StagedReplacement {
    std::filesystem::path target;
    std::filesystem::path temporary;
    std::string target_name;
    std::string temporary_name;
    bool anchored = false;
    bool remove_target = false;
};

struct PreparedAttemptPublication {
    vt::QueuePublicationAnchor subtitle_anchor;
    std::vector<StagedReplacement> checkpoints;
    StagedReplacement zh_srt;
    StagedReplacement ja_srt;
    StagedReplacement succeeded_job_db;
    StagedReplacement subtitle_exists_job_db;
    std::filesystem::path subtitle_exists_db_source;
    bool preserve_existing_srt = false;

    ~PreparedAttemptPublication() {
        auto remove_temporary = [this](const StagedReplacement& replacement) {
            if (replacement.anchored && !replacement.temporary_name.empty()) {
                try {
                    subtitle_anchor.remove_entry(replacement.temporary_name);
                } catch (...) {
                }
            } else if (!replacement.temporary.empty()) {
                std::error_code ignored;
                std::filesystem::remove(replacement.temporary, ignored);
            }
        };
        for (const StagedReplacement& checkpoint : checkpoints) {
            remove_temporary(checkpoint);
        }
        remove_temporary(zh_srt);
        remove_temporary(ja_srt);
        remove_temporary(succeeded_job_db);
        remove_temporary(subtitle_exists_job_db);
        if (!subtitle_exists_db_source.empty()) {
            std::error_code ignored;
            std::filesystem::remove(subtitle_exists_db_source, ignored);
        }
    }
};

std::filesystem::path publication_temporary_path(
    const std::filesystem::path& target,
    const vt::QueueTask& task,
    const std::string& role) {
    return target.parent_path() /
           ("." + target.filename().string() + ".publish-task-" +
            std::to_string(task.id) + "-lease-" +
            std::to_string(task.lease_generation) + "-" + role);
}

bool is_older_publication_temporary(
    const std::string& name,
    const std::string& target_filename,
    const std::string& role,
    const vt::QueueTask& task) {
    const std::string prefix =
        "." + target_filename + ".publish-task-" +
        std::to_string(task.id) + "-lease-";
    const std::string suffix = "-" + role;
    if (name.size() <= prefix.size() + suffix.size() ||
        name.compare(0, prefix.size(), prefix) != 0 ||
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
        return false;
    }

    const std::size_t generation_size =
        name.size() - prefix.size() - suffix.size();
    const std::string generation_text =
        name.substr(prefix.size(), generation_size);
    std::int64_t generation = 0;
    const auto parsed = std::from_chars(
        generation_text.data(),
        generation_text.data() + generation_text.size(),
        generation);
    return parsed.ec == std::errc{} &&
           parsed.ptr == generation_text.data() + generation_text.size() &&
           generation < task.lease_generation;
}

void garbage_collect_anchored_publication_temporaries(
    const vt::QueuePublicationAnchor& anchor,
    const vt::PathPlan& plan,
    const vt::QueueTask& task) {
    const std::vector<std::pair<std::string, std::string>> targets = {
        {plan.zh_srt_path.filename().string(), "zh-srt"},
        {plan.ja_srt_path.filename().string(), "ja-srt"},
    };
    const int duplicated_directory =
        ::fcntl(anchor.directory_fd(), F_DUPFD_CLOEXEC, 3);
    if (duplicated_directory < 0) {
        throw std::runtime_error(
            "containment:input_changed: cannot duplicate publication directory");
    }
    DIR* directory = ::fdopendir(duplicated_directory);
    if (directory == nullptr) {
        (void)::close(duplicated_directory);
        throw std::runtime_error(
            "containment:input_changed: cannot inspect publication directory");
    }

    std::vector<std::string> abandoned;
    errno = 0;
    while (dirent* entry = ::readdir(directory)) {
        const std::string name(entry->d_name);
        bool matches = false;
        for (const auto& [target_filename, role] : targets) {
            if (is_older_publication_temporary(
                    name, target_filename, role, task)) {
                matches = true;
                break;
            }
        }
        if (!matches) {
            continue;
        }
        struct stat info {};
        if (::fstatat(
                anchor.directory_fd(),
                name.c_str(),
                &info,
                AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(info.st_mode)) {
            abandoned.push_back(name);
        } else if (errno != ENOENT) {
            (void)::closedir(directory);
            throw std::runtime_error(
                "containment:input_changed: cannot inspect publication temporary");
        }
        errno = 0;
    }
    const int read_error = errno;
    (void)::closedir(directory);
    if (read_error != 0) {
        throw std::runtime_error(
            "containment:input_changed: cannot enumerate publication directory");
    }
    for (const std::string& name : abandoned) {
        anchor.remove_entry(name);
    }
}

void garbage_collect_older_publication_temporaries(
    const vt::PathPlan& plan,
    const vt::QueueTask& task,
    const vt::QueuePublicationAnchor* subtitle_anchor) {
    std::vector<std::pair<std::filesystem::path, std::string>> targets = {
        {plan.workspace_dir / "audio.wav", "audio"},
        {plan.workspace_dir / "artifacts" / "asr.ja.jsonl", "asr"},
        {plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl",
         "translated"},
        {plan.job_db_path, "job-db"},
        {plan.job_db_path, "job-db-subtitle-exists"},
    };
    if (subtitle_anchor == nullptr) {
        targets.push_back({plan.zh_srt_path, "zh-srt"});
        targets.push_back({plan.ja_srt_path, "ja-srt"});
    } else {
        garbage_collect_anchored_publication_temporaries(
            *subtitle_anchor, plan, task);
    }

    for (const auto& [target, role] : targets) {
        const std::filesystem::path directory = target.parent_path();
        if (!std::filesystem::is_directory(directory)) {
            continue;
        }
        std::vector<std::filesystem::path> abandoned;
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            if (!entry.is_regular_file()) {
                continue;
            }
            const std::string name = entry.path().filename().string();
            if (!is_older_publication_temporary(
                    name, target.filename().string(), role, task)) {
                continue;
            }
            abandoned.push_back(entry.path());
        }
        for (const std::filesystem::path& path : abandoned) {
            std::error_code error;
            std::filesystem::remove(path, error);
            if (error) {
                throw std::filesystem::filesystem_error(
                    "cannot remove abandoned publication temporary",
                    path,
                    error);
            }
        }
    }
}

StagedReplacement stage_replacement(const std::filesystem::path& source,
                                    const std::filesystem::path& target,
                                    const vt::QueueTask& task,
                                    const std::string& role,
                                    bool remove_when_absent) {
    StagedReplacement replacement;
    replacement.target = target;
    if (!std::filesystem::is_regular_file(source)) {
        replacement.remove_target = remove_when_absent;
        return replacement;
    }
    if (std::filesystem::is_regular_file(target) &&
        std::filesystem::equivalent(source, target)) {
        return replacement;
    }

    if (!target.parent_path().empty()) {
        std::filesystem::create_directories(target.parent_path());
    }
    replacement.temporary = publication_temporary_path(target, task, role);
    std::error_code ignored;
    std::filesystem::remove(replacement.temporary, ignored);
    std::error_code link_error;
    std::filesystem::create_hard_link(
        source, replacement.temporary, link_error);
    if (link_error) {
        vt::atomic_copy_file(source, replacement.temporary);
    }
    return replacement;
}

StagedReplacement stage_anchored_replacement(
    const std::filesystem::path& source,
    const std::filesystem::path& target,
    const vt::QueueTask& task,
    const std::string& role,
    bool remove_when_absent,
    const vt::QueuePublicationAnchor& anchor) {
    StagedReplacement replacement;
    replacement.target = target;
    replacement.target_name = target.filename().string();
    replacement.anchored = true;
    if (!std::filesystem::is_regular_file(source)) {
        replacement.remove_target = remove_when_absent;
        return replacement;
    }
    replacement.temporary = publication_temporary_path(target, task, role);
    replacement.temporary_name = replacement.temporary.filename().string();
    anchor.stage_file(source, replacement.temporary_name);
    return replacement;
}

void commit_replacement(
    StagedReplacement& replacement,
    const vt::QueuePublicationAnchor* anchor = nullptr) {
    if (replacement.anchored && anchor == nullptr) {
        throw std::runtime_error(
            "containment:invalid_contract: a publication anchor is required");
    }
    if (replacement.remove_target) {
        if (replacement.anchored) {
            anchor->remove_entry(replacement.target_name);
            return;
        }
        std::error_code error;
        std::filesystem::remove(replacement.target, error);
        if (error) {
            throw std::filesystem::filesystem_error(
                "cannot remove obsolete checkpoint", replacement.target, error);
        }
        return;
    }
    if (replacement.temporary.empty()) {
        return;
    }
    if (replacement.anchored) {
        anchor->replace_entry(
            replacement.temporary_name, replacement.target_name);
        replacement.temporary.clear();
        replacement.temporary_name.clear();
        return;
    }
    std::filesystem::rename(replacement.temporary, replacement.target);
    replacement.temporary.clear();
}

bool commit_no_clobber(
    StagedReplacement& replacement,
    const vt::QueuePublicationAnchor* anchor = nullptr) {
    if (replacement.temporary.empty()) {
        return true;
    }
    if (replacement.anchored) {
        if (anchor == nullptr) {
            throw std::runtime_error(
                "containment:invalid_contract: a publication anchor is required");
        }
        return anchor->install_entry_if_absent(
                   replacement.temporary_name, replacement.target_name) ==
               vt::QueuePublicationInstallOutcome::Installed;
    }
    if (::link(replacement.temporary.c_str(), replacement.target.c_str()) == 0) {
        return true;
    }
    if (errno == EEXIST) {
        return false;
    }
    throw std::system_error(
        errno,
        std::generic_category(),
        "cannot install subtitle without overwrite: " + replacement.target.string());
}

void mark_export_skipped(const std::filesystem::path& job_db_path,
                         const vt::PathPlan& canonical_plan) {
    vt::JobDb db = vt::JobDb::open(job_db_path);
    db.initialize();
    db.set_stage_status("export", vt::StageStatus::Partial);
    vt::PerformanceEvent event;
    event.kind = "stage";
    event.name = "export";
    event.status = "skipped";
    event.started_at_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    event.error = "subtitle destination already exists: " +
                  canonical_plan.zh_srt_path.string();
    db.record_performance_event(event);
}

void prepare_attempt_publication(
    QueueTaskAttempt& attempt,
    const vt::QueueTask& task,
    PreparedAttemptPublication& publication,
    bool include_subtitles) {
    const vt::QueuePublicationAnchor* subtitle_anchor =
        publication.subtitle_anchor.enabled()
            ? &publication.subtitle_anchor
            : nullptr;
    garbage_collect_older_publication_temporaries(
        attempt.canonical_plan, task, subtitle_anchor);
    publication.preserve_existing_srt = attempt.options.preserve_existing_srt;

    if (std::filesystem::is_regular_file(attempt.attempt_plan.job_db_path)) {
        vt::JobDb db = vt::JobDb::open(attempt.attempt_plan.job_db_path);
        db.initialize();
        rebase_artifact(db, "audio.wav",
                        attempt.canonical_plan.workspace_dir / "audio.wav");
        rebase_artifact(
            db, "asr.ja.jsonl",
            attempt.canonical_plan.workspace_dir / "artifacts" / "asr.ja.jsonl");
        rebase_artifact(
            db, "translated.zh-TW.jsonl",
            attempt.canonical_plan.workspace_dir / "artifacts" /
                "translated.zh-TW.jsonl");
        rebase_artifact(db, "zh-TW.srt", attempt.canonical_plan.zh_srt_path);
        rebase_artifact(db, "ja.srt", attempt.canonical_plan.ja_srt_path);
    }

    publication.checkpoints.push_back(stage_replacement(
        attempt.attempt_plan.workspace_dir / "audio.wav",
        attempt.canonical_plan.workspace_dir / "audio.wav",
        task,
        "audio",
        true));
    publication.checkpoints.push_back(stage_replacement(
        attempt.attempt_plan.workspace_dir / "artifacts" / "asr.ja.jsonl",
        attempt.canonical_plan.workspace_dir / "artifacts" / "asr.ja.jsonl",
        task,
        "asr",
        true));
    publication.checkpoints.push_back(stage_replacement(
        attempt.attempt_plan.workspace_dir / "artifacts" /
            "translated.zh-TW.jsonl",
        attempt.canonical_plan.workspace_dir / "artifacts" /
            "translated.zh-TW.jsonl",
        task,
        "translated",
        true));
    if (include_subtitles && subtitle_anchor != nullptr) {
        publication.zh_srt = stage_anchored_replacement(
            attempt.attempt_plan.zh_srt_path,
            attempt.canonical_plan.zh_srt_path,
            task,
            "zh-srt",
            false,
            *subtitle_anchor);
        publication.ja_srt = stage_anchored_replacement(
            attempt.attempt_plan.ja_srt_path,
            attempt.canonical_plan.ja_srt_path,
            task,
            "ja-srt",
            false,
            *subtitle_anchor);
    } else if (include_subtitles) {
        publication.zh_srt = stage_replacement(
            attempt.attempt_plan.zh_srt_path,
            attempt.canonical_plan.zh_srt_path,
            task,
            "zh-srt",
            false);
        publication.ja_srt = stage_replacement(
            attempt.attempt_plan.ja_srt_path,
            attempt.canonical_plan.ja_srt_path,
            task,
            "ja-srt",
            false);
    }
    publication.succeeded_job_db = stage_replacement(
        attempt.attempt_plan.job_db_path,
        attempt.canonical_plan.job_db_path,
        task,
        "job-db",
        false);

    if (publication.preserve_existing_srt &&
        !publication.zh_srt.temporary.empty()) {
        publication.subtitle_exists_db_source =
            attempt.attempt_root / "job.subtitle-exists.sqlite";
        vt::atomic_copy_file(
            attempt.attempt_plan.job_db_path,
            publication.subtitle_exists_db_source);
        mark_export_skipped(
            publication.subtitle_exists_db_source, attempt.canonical_plan);
        publication.subtitle_exists_job_db = stage_replacement(
            publication.subtitle_exists_db_source,
            attempt.canonical_plan.job_db_path,
            task,
            "job-db-subtitle-exists",
            false);
    }
}

AttemptPublishOutcome publish_queue_task_attempt(vt::QueueDb& queue,
                                                 const vt::CliParseResult& parsed,
                                                 const vt::QueueTask& task,
                                                 QueueTaskAttempt& attempt,
                                                 bool finalize_task,
                                                 const std::function<void()>&
                                                     before_terminal_fence = {}) {
    vt::validate_queue_containment(
        attempt.containment, attempt.canonical_plan.input_path);
    PreparedAttemptPublication publication;
    if (attempt.containment_handle.enabled()) {
        publication.subtitle_anchor =
            attempt.containment_handle.open_publication_anchor();
    }
    prepare_attempt_publication(
        attempt, task, publication, !attempt.options.retranslate || finalize_task);
    bool subtitle_exists = false;
    auto commit_publication = [&]() -> std::optional<std::string> {
        vt::validate_queue_containment(
            attempt.containment, attempt.canonical_plan.input_path);
        for (StagedReplacement& checkpoint : publication.checkpoints) {
            commit_replacement(checkpoint);
        }

        vt::QueuePublicationAnchor commit_anchor;
        const vt::QueuePublicationAnchor* adjacent_anchor = nullptr;
        if (attempt.containment_handle.enabled()) {
            commit_anchor = vt::open_queue_publication_anchor_for_commit(
                attempt.containment_handle,
                attempt.containment,
                attempt.canonical_plan.input_path,
                publication.subtitle_anchor);
            adjacent_anchor = &commit_anchor;
        }

        if (publication.preserve_existing_srt) {
            subtitle_exists =
                !commit_no_clobber(publication.zh_srt, adjacent_anchor);
        } else {
            commit_replacement(publication.zh_srt, adjacent_anchor);
        }
        if (!subtitle_exists) {
            commit_replacement(publication.ja_srt, adjacent_anchor);
        }
        commit_replacement(
            subtitle_exists ? publication.subtitle_exists_job_db
                            : publication.succeeded_job_db);
        if (subtitle_exists) {
            return std::string("subtitle_exists");
        }
        return std::nullopt;
    };

    bool owned = false;
    if (finalize_task) {
        if (before_terminal_fence) {
            before_terminal_fence();
        }
        owned = queue.finalize_task_with_ownership(
            task.id,
            parsed.worker_id,
            task.lease_generation,
            commit_publication);
    } else {
        owned = queue.with_task_ownership(
            task.id,
            parsed.worker_id,
            task.lease_generation,
            [&] { (void)commit_publication(); });
    }
    if (!owned) {
        return AttemptPublishOutcome::OwnershipLost;
    }
    return subtitle_exists ? AttemptPublishOutcome::SubtitleExists
                           : AttemptPublishOutcome::Published;
}

QueueTaskResult execute_queue_task(
    vt::QueueDb& queue,
    const vt::CliParseResult& parsed,
    const vt::QueueTask& task,
    const vt::CancellationCheck& cancellation_requested,
    const std::function<void()>& before_terminal_fence) {
    const std::optional<vt::QueueJob> job = queue.job(task.job_id);
    if (!job.has_value()) {
        throw std::runtime_error("queue job not found: " + std::to_string(task.job_id));
    }

    vt::QueueContainmentHandle containment_handle =
        vt::open_validated_queue_containment_handle(
            job->containment, job->input_path);

    const std::filesystem::path input(job->input_path);
    const std::filesystem::path subtitle =
        input.parent_path() / (input.stem().string() + ".srt");
    const bool retranslate = json_bool_value(job->options_json, "retranslate", false);
    if (task.stage == "whole" && !retranslate) {
        const bool subtitle_exists = containment_handle.enabled()
                                         ? containment_handle
                                                   .open_publication_anchor()
                                                   .classify_entry_no_follow(
                                                       subtitle.filename().string()) ==
                                               vt::QueuePublicationEntryKind::RegularFile
                                         : std::filesystem::is_regular_file(subtitle);
        if (subtitle_exists) {
            return QueueTaskResult{QueueTaskOutcome::Skipped, false};
        }
    }

    QueueTaskAttempt attempt = prepare_queue_task_attempt(
        parsed, *job, task, std::move(containment_handle));
    AttemptRootCleanup attempt_cleanup(attempt.attempt_root);
    attempt.options.cancellation_requested = cancellation_requested;
    if (task.stage == "whole") {
        attempt.options.preserve_existing_srt = !retranslate;
    }

    QueueTaskOutcome outcome = QueueTaskOutcome::Completed;
    try {
        if (task.stage == "whole") {
            (void)vt::run_pipeline(attempt.options);
        } else {
            vt::PathPlan plan = vt::prepare_pipeline_workspace(attempt.options);
            if (task.stage == "audio") {
                vt::run_audio_stage(attempt.options, plan);
            } else if (task.stage == "asr") {
                vt::run_asr_stage(attempt.options, plan);
            } else if (task.stage == "translate") {
                vt::run_translate_stage(attempt.options, plan);
            } else if (task.stage == "export") {
                vt::run_export_stage(attempt.options, plan);
            } else {
                throw std::runtime_error("unknown queued stage: " + task.stage);
            }
        }
    } catch (...) {
        if (publish_queue_task_attempt(
                queue, parsed, task, attempt, false) ==
            AttemptPublishOutcome::OwnershipLost) {
            throw std::runtime_error("lost queue task ownership before checkpoint publication");
        }
        throw;
    }

    const AttemptPublishOutcome publication =
        publish_queue_task_attempt(
            queue,
            parsed,
            task,
            attempt,
            true,
            before_terminal_fence);
    if (publication == AttemptPublishOutcome::OwnershipLost) {
        throw std::runtime_error("lost queue task ownership before checkpoint publication");
    }
    if (publication == AttemptPublishOutcome::SubtitleExists) {
        outcome = QueueTaskOutcome::Skipped;
    }
    return QueueTaskResult{outcome, true};
}

int queue_worker(const vt::CliParseResult& parsed) {
    const std::filesystem::path database_path =
        queue_db_path(parsed.options.workspace_root);
    vt::QueueDb queue = vt::QueueDb::open(database_path);
    queue.initialize();

    while (true) {
        if (termination_requested()) {
            return termination_exit_code();
        }
        queue.record_worker_heartbeat(parsed.worker_id, parsed.worker_stages);
        std::optional<vt::QueueTask> task = queue.lease_next_task(
            parsed.worker_id, parsed.worker_stages, parsed.worker_lease_ms);
        if (!task.has_value()) {
            if (parsed.worker_once) {
                std::cout << "no queued task\n";
                return 0;
            }
            if (parsed.worker_drain &&
                !queue.has_incomplete_tasks_for_stages(parsed.worker_stages)) {
                std::cout << "queue drained\n";
                return 0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(parsed.worker_poll_ms));
            continue;
        }

        TaskLeaseRenewal renewal(
            database_path,
            task->id,
            parsed.worker_id,
            task->lease_generation,
            parsed.worker_stages,
            parsed.worker_lease_ms);
        try {
            const QueueTaskResult result = execute_queue_task(
                queue,
                parsed,
                *task,
                [&renewal] {
                    return renewal.lost() || termination_requested();
                },
                [&renewal] { renewal.stop(); });
            renewal.stop();
            if (renewal.lost()) {
                std::cerr << "lost task " << task->id << " lease during pipeline\n";
                if (parsed.worker_once) {
                    return 2;
                }
                continue;
            }

            if (!result.terminal_transitioned) {
                const bool transitioned = result.outcome == QueueTaskOutcome::Completed
                    ? queue.complete_task(
                          task->id, parsed.worker_id, task->lease_generation)
                    : queue.skip_task(task->id,
                                      parsed.worker_id,
                                      task->lease_generation,
                                      "subtitle_exists");
                if (!transitioned) {
                    std::cerr << "lost task " << task->id
                              << " ownership before terminal update\n";
                    if (parsed.worker_once) {
                        return 2;
                    }
                    continue;
                }
            }
            if (result.outcome == QueueTaskOutcome::Completed) {
                std::cout << "completed task " << task->id << " " << task->stage << "\n";
            } else {
                std::cout << "skipped task " << task->id << " " << task->stage << "\n";
            }
        } catch (const std::exception& error) {
            renewal.stop();
            if (termination_requested()) {
                (void)queue.release_tasks_for_worker(parsed.worker_id);
                return termination_exit_code();
            }
            if (renewal.lost()) {
                std::cerr << "lost task " << task->id << " lease: " << error.what() << "\n";
                if (parsed.worker_once) {
                    return 2;
                }
                continue;
            }
            if (!queue.fail_task(task->id,
                                 parsed.worker_id,
                                 task->lease_generation,
                                 error.what(),
                                 parsed.worker_max_attempts,
                                 1000)) {
                std::cerr << "lost task " << task->id
                          << " ownership before failure update\n";
                if (parsed.worker_once) {
                    return 2;
                }
                continue;
            }
            std::cerr << "failed task " << task->id << ": " << error.what() << "\n";
            if (parsed.worker_once) {
                return 2;
            }
        }

        if (parsed.worker_once) {
            return 0;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int index = 1; index < argc; ++index) {
        args.emplace_back(argv[index]);
    }

    try {
        install_termination_handlers();
        vt::set_process_cancellation_grace(std::chrono::milliseconds(500));
        vt::CliParseResult parsed = vt::parse_cli_args(args);
        parsed.options.cancellation_requested = [] {
            return termination_requested();
        };
        if (parsed.show_help) {
            std::cout << vt::usage_text();
            return 0;
        }

        switch (parsed.command) {
            case vt::CliCommand::Run:
                return run_direct(parsed);
            case vt::CliCommand::QueueSubmit:
                return queue_submit(parsed);
            case vt::CliCommand::QueueStatus:
                return queue_status(parsed);
            case vt::CliCommand::QueueReleaseWorker:
                return queue_release_worker(parsed);
            case vt::CliCommand::QueueWorker:
                return queue_worker(parsed);
            case vt::CliCommand::QueueWorkers:
                return queue_workers(parsed);
        }
    } catch (const std::exception& error) {
        if (termination_requested()) {
            return termination_exit_code();
        }
        std::cerr << "error: " << error.what() << "\n\n" << vt::usage_text();
        return 2;
    }
    return 2;
}
