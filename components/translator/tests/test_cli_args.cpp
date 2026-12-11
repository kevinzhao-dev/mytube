#include "cli_args.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_parses_fixture_workspace_resume_and_input() {
    vt::CliParseResult result = vt::parse_cli_args({
        "--fixture",
        "--workspace-root",
        "/tmp/translate-output",
        "--resume",
        "/clips/sample.mp4",
    });

    expect(!result.show_help, "normal parse should not show help");
    expect(result.options.fixture, "fixture flag should be parsed");
    expect(result.options.resume, "resume flag should be parsed");
    expect(result.options.workspace_root == fs::path("/tmp/translate-output"),
           "workspace root should be parsed");
    expect(result.options.input_path == fs::path("/clips/sample.mp4"),
           "input path should be parsed");
    expect(result.options.translator_endpoint.model == "qwen3.8:27b",
           "the direct CLI should default to Qwen3.8 27B");
}

void test_no_resume_overrides_default_resume() {
    vt::CliParseResult result = vt::parse_cli_args({
        "--fixture",
        "--no-resume",
        "/clips/sample.mp4",
    });

    expect(!result.options.resume, "no-resume should disable resume");
}

void test_retranslation_disables_resume() {
    const vt::CliParseResult retranslate = vt::parse_cli_args({
        "queue-submit", "--queue-mode", "whole", "--retranslate", "/clips/sample.mp4",
    });
    expect(retranslate.options.retranslate && !retranslate.options.resume,
           "retranslation must be explicit and disable saved results");
}

void test_export_ja_srt_is_opt_in() {
    vt::CliParseResult default_result = vt::parse_cli_args({
        "--fixture",
        "/clips/sample.mp4",
    });
    expect(!default_result.options.export_ja_srt,
           "Japanese SRT export should be disabled by default");

    vt::CliParseResult enabled_result = vt::parse_cli_args({
        "--fixture",
        "--export-ja-srt",
        "/clips/sample.mp4",
    });
    expect(enabled_result.options.export_ja_srt,
           "export-ja-srt should enable Japanese SRT export");
}

void test_completed_audio_cleanup_is_on_by_default_with_opt_out() {
    vt::CliParseResult default_result = vt::parse_cli_args({
        "--fixture",
        "/clips/sample.mp4",
    });
    expect(default_result.options.cleanup_completed_audio,
           "completed audio cleanup should be enabled by default");

    vt::CliParseResult keep_audio_result = vt::parse_cli_args({
        "--fixture",
        "--keep-workspace-audio",
        "/clips/sample.mp4",
    });
    expect(!keep_audio_result.options.cleanup_completed_audio,
           "keep-workspace-audio should disable completed audio cleanup");
}

void test_rejects_missing_input() {
    bool rejected = false;
    try {
        (void)vt::parse_cli_args({"--fixture"});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    expect(rejected, "missing input should be rejected");
}

void test_help_parse() {
    vt::CliParseResult result = vt::parse_cli_args({"--help"});
    expect(result.show_help, "help should request usage output");
    expect(vt::usage_text().find("--export-ja-srt") != std::string::npos,
           "help should mention Japanese SRT opt-in flag");
    expect(vt::usage_text().find("--asr-backend") != std::string::npos,
           "help should mention ASR backend option");
    expect(vt::usage_text().find("--keep-workspace-audio") != std::string::npos,
           "help should mention the audio cleanup opt-out flag");
}

void test_parses_real_runtime_options() {
    vt::CliParseResult result = vt::parse_cli_args({
        "--ffmpeg",
        "ffmpeg",
        "--whisper-cli",
        "/Users/me/whisper.cpp/build/bin/whisper-cli",
        "--whisper-model",
        "/models/ggml-large-v3-turbo.bin",
        "--curl",
        "curl",
        "--translator",
        "llamacpp",
        "--translator-model",
        "qwen-translation-27b",
        "--translator-base-url",
        "http://127.0.0.1:18080/v1",
        "/clips/sample.mp4",
    });

    expect(result.options.ffmpeg_executable == fs::path("ffmpeg"), "ffmpeg option should parse");
    expect(result.options.whisper_executable == fs::path("/Users/me/whisper.cpp/build/bin/whisper-cli"),
           "whisper executable should parse");
    expect(result.options.whisper_model == fs::path("/models/ggml-large-v3-turbo.bin"),
           "whisper model should parse");
    expect(result.options.curl_executable == fs::path("curl"), "curl option should parse");
    expect(result.options.translator_endpoint.provider == vt::TranslatorProvider::LlamaCpp,
           "translator provider should parse");
    expect(result.options.translator_endpoint.model == "qwen-translation-27b",
           "translator model should parse");
    expect(result.options.translator_endpoint.base_url == "http://127.0.0.1:18080/v1",
           "translator base URL should parse");
}

void test_rejects_unknown_translator_provider() {
    bool rejected = false;
    try {
        (void)vt::parse_cli_args({"--translator", "mystery", "/clips/sample.mp4"});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    expect(rejected, "unknown translator provider should be rejected");
}

void test_whispercpp_is_the_only_supported_asr_backend() {
    vt::CliParseResult result = vt::parse_cli_args({
        "--fixture", "--asr-backend", "whispercpp", "/clips/sample.mp4",
    });

    expect(result.options.asr_backend == vt::AsrBackend::WhisperCpp,
           "whispercpp backend should remain supported");
    expect(vt::usage_text().find("hf-kotoba") == std::string::npos,
           "help must not advertise the removed HF backend");
    expect(vt::usage_text().find("--hf-asr-") == std::string::npos,
           "help must not advertise removed HF options");
}

void test_removed_hf_asr_inputs_are_rejected() {
    bool backend_rejected = false;
    try {
        (void)vt::parse_cli_args({
            "--asr-backend", "hf-kotoba", "/clips/sample.mp4",
        });
    } catch (const std::invalid_argument&) {
        backend_rejected = true;
    }
    expect(backend_rejected, "removed HF backend must be rejected");

    bool option_rejected = false;
    try {
        (void)vt::parse_cli_args({
            "--hf-asr-model", "removed/model", "/clips/sample.mp4",
        });
    } catch (const std::invalid_argument&) {
        option_rejected = true;
    }
    expect(option_rejected, "removed HF options must be rejected");
}

void test_rejects_unknown_asr_backend() {
    bool rejected = false;
    try {
        (void)vt::parse_cli_args({"--asr-backend", "mystery", "/clips/sample.mp4"});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    expect(rejected, "unknown ASR backend should be rejected");
}

void test_queue_submit_parses() {
    vt::CliParseResult result = vt::parse_cli_args({
        "queue-submit",
        "--workspace-root",
        "/tmp/translate-output",
        "--queue-mode",
        "whole",
        "/clips/a.mp4",
    });

    expect(result.command == vt::CliCommand::QueueSubmit, "command should be queue submit");
    expect(result.queue_mode == "whole", "queue mode should parse");
    expect(result.options.workspace_root == fs::path("/tmp/translate-output"),
           "workspace root should parse for queue submit");
    expect(result.options.input_path == fs::path("/clips/a.mp4"), "input path should parse");
}

void test_queue_endpoint_policy_and_worker_override_parse() {
    const vt::CliParseResult default_submit = vt::parse_cli_args({
        "queue-submit",
        "--queue-mode", "whole",
        "/clips/default.mp4",
    });
    expect(default_submit.translator_endpoint_policy ==
               vt::TranslatorEndpointPolicy::Pinned,
           "direct queue submissions should remain pinned by default");

    const vt::CliParseResult managed_submit = vt::parse_cli_args({
        "queue-submit",
        "--queue-mode", "whole",
        "--translator", "llamacpp",
        "--translator-endpoint-policy", "managed",
        "/clips/managed.mp4",
    });
    expect(managed_submit.translator_endpoint_policy ==
               vt::TranslatorEndpointPolicy::Managed,
           "managed submission policy should parse");

    const vt::CliParseResult pinned_submit = vt::parse_cli_args({
        "queue-submit",
        "--translator-endpoint-policy", "pinned",
        "/clips/pinned.mp4",
    });
    expect(pinned_submit.translator_endpoint_policy ==
               vt::TranslatorEndpointPolicy::Pinned,
           "explicit pinned submission policy should parse");

    const vt::CliParseResult worker = vt::parse_cli_args({
        "queue-worker",
        "--worker-id", "web-1",
        "--stages", "whole",
        "--managed-translator-base-url", "http://127.0.0.1:18081/v1",
        "--managed-translator-model", "qwen3.8-27b-local",
    });
    expect(worker.managed_translator_base_url ==
               std::optional<std::string>("http://127.0.0.1:18081/v1"),
           "worker managed URL should parse");
    expect(worker.managed_translator_model ==
               std::optional<std::string>("qwen3.8-27b-local"),
           "worker managed model should parse");
}

void test_rejects_invalid_or_misplaced_endpoint_policy_options() {
    const std::vector<std::vector<std::string>> invalid_arguments{
        {"queue-submit", "--translator-endpoint-policy", "automatic", "/clips/a.mp4"},
        {"queue-submit", "--translator", "ollama",
         "--translator-endpoint-policy", "managed", "/clips/a.mp4"},
        {"run", "--translator-endpoint-policy", "managed", "/clips/a.mp4"},
        {"queue-worker", "--managed-translator-base-url",
         "http://127.0.0.1:18081/v1"},
        {"queue-worker", "--managed-translator-model", "qwen3.8-27b-local"},
        {"queue-worker", "--managed-translator-base-url", "127.0.0.1:18081/v1",
         "--managed-translator-model", "qwen3.8-27b-local"},
        {"queue-worker", "--managed-translator-base-url", "http://127.0.0.1:18081/v1",
         "--managed-translator-model", ""},
        {"queue-status", "--managed-translator-base-url",
         "http://127.0.0.1:18081/v1", "--managed-translator-model", "qwen3.8-27b-local"},
    };

    for (const std::vector<std::string>& args : invalid_arguments) {
        bool rejected = false;
        try {
            (void)vt::parse_cli_args(args);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "invalid or misplaced managed endpoint options should be rejected");
    }
}

void test_queue_submit_parses_complete_canonical_containment_contract() {
    vt::CliParseResult result = vt::parse_cli_args({
        "queue-submit",
        "--queue-mode", "whole",
        "--containment-policy", "canonical-v1",
        "--logical-input-path", "/library/link/clip.mp4",
        "--permitted-library-root", "/library",
        "--permitted-library-root-device", "16777234",
        "--permitted-library-root-inode", "9007199254740993",
        "--input-device", "16777234",
        "--input-inode", "9007199254740995",
        "/library/real/clip.mp4",
    });

    expect(result.containment.policy == "canonical-v1", "containment policy should parse");
    expect(result.containment.logical_input_path == "/library/link/clip.mp4",
           "logical input path should parse independently from canonical input");
    expect(result.containment.permitted_library_root == "/library",
           "canonical permitted root should parse");
    expect(result.containment.permitted_library_root_device == "16777234",
           "root device should remain a decimal string");
    expect(result.containment.permitted_library_root_inode == "9007199254740993",
           "root inode must not lose JavaScript precision");
    expect(result.containment.input_device == "16777234",
           "input device should remain a decimal string");
    expect(result.containment.input_inode == "9007199254740995",
           "input inode must not lose JavaScript precision");
}

void test_queue_submit_rejects_partial_or_non_whole_containment_contracts() {
    bool partial_rejected = false;
    try {
        (void)vt::parse_cli_args({
            "queue-submit", "--queue-mode", "whole",
            "--containment-policy", "canonical-v1",
            "/library/clip.mp4",
        });
    } catch (const std::invalid_argument&) {
        partial_rejected = true;
    }
    expect(partial_rejected, "a partial containment contract must be rejected");

    bool stage_rejected = false;
    try {
        (void)vt::parse_cli_args({
            "queue-submit", "--queue-mode", "stage",
            "--containment-policy", "canonical-v1",
            "--logical-input-path", "/library/clip.mp4",
            "--permitted-library-root", "/library",
            "--permitted-library-root-device", "1",
            "--permitted-library-root-inode", "2",
            "--input-device", "1",
            "--input-inode", "3",
            "/library/clip.mp4",
        });
    } catch (const std::invalid_argument&) {
        stage_rejected = true;
    }
    expect(stage_rejected, "strict containment should be opt-in only for whole jobs");
}

void test_queue_worker_parses_stage_filter() {
    vt::CliParseResult result = vt::parse_cli_args({
        "queue-worker",
        "--workspace-root",
        "/tmp/translate-output",
        "--worker-id",
        "worker-a",
        "--stages",
        "whole,audio,asr,translate,export",
        "--once",
    });

    expect(result.command == vt::CliCommand::QueueWorker, "command should be queue worker");
    expect(result.worker_id == "worker-a", "worker ID should parse");
    expect(result.worker_once, "worker once should parse");
    expect(result.worker_stages.size() == 5, "stage list should parse");
    expect(result.worker_stages[0] == "whole", "first stage should parse");
    expect(result.worker_stages[4] == "export", "last stage should parse");
}

void test_queue_workers_parses_active_window() {
    vt::CliParseResult result = vt::parse_cli_args({
        "queue-workers",
        "--workspace-root",
        "/tmp/translate-output",
        "--active-within-ms",
        "45000",
    });

    expect(result.command == vt::CliCommand::QueueWorkers, "command should be queue workers");
    expect(result.worker_active_within_ms == 45000, "active worker window should parse");
    expect(result.options.workspace_root == fs::path("/tmp/translate-output"),
           "workspace root should parse for queue workers");
}

void test_parses_json_queue_status() {
    const vt::CliParseResult parsed = vt::parse_cli_args({
        "queue-status", "--json", "--page-size", "17", "--cursor", "v1:900:123"});
    expect(parsed.command == vt::CliCommand::QueueStatus, "command should be queue status");
    expect(parsed.json_output, "queue status should request JSON");
    expect(parsed.queue_status_page_size == 17,
           "machine queue status should parse its page size");
    expect(parsed.queue_status_snapshot_max_job_id == 900,
           "machine queue status should parse its cursor high-watermark");
    expect(parsed.queue_status_after_job_id == 123,
           "machine queue status should parse its cursor position");

    const vt::CliParseResult defaults =
        vt::parse_cli_args({"queue-status", "--json"});
    expect(defaults.queue_status_page_size == 100,
           "machine queue status should default to 100 jobs per page");
    expect(!defaults.queue_status_snapshot_max_job_id.has_value() &&
               !defaults.queue_status_after_job_id.has_value(),
           "the first machine page should not invent a continuation cursor");
}

void test_rejects_invalid_or_non_machine_queue_status_paging() {
    const std::vector<std::vector<std::string>> invalid_arguments{
        {"queue-status", "--json", "--page-size", "0"},
        {"queue-status", "--json", "--page-size", "101"},
        {"queue-status", "--json", "--cursor", "v2:9:1"},
        {"queue-status", "--json", "--cursor", "v1:9"},
        {"queue-status", "--json", "--cursor", "v1:9:10"},
        {"queue-status", "--json", "--cursor", "v1:-1:0"},
        {"queue-status", "--json", "--cursor", "v1:+9:0"},
        {"queue-status", "--json", "--cursor", "v1:09:1"},
        {"queue-status", "--json", "--cursor", "v1:9:01"},
        {"queue-status", "--json", "--cursor", "v1:9:1x"},
        {"queue-status", "--json", "--cursor", "v1:999999999999999999999999:1"},
        {"queue-status", "--page-size", "10"},
        {"queue-status", "--cursor", "v1:9:1"},
        {"queue-worker", "--page-size", "10"},
    };
    for (const std::vector<std::string>& args : invalid_arguments) {
        bool rejected = false;
        try {
            (void)vt::parse_cli_args(args);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "invalid or non-machine paging arguments should be rejected");
    }
}

void test_parses_queue_release_worker() {
    const vt::CliParseResult parsed =
        vt::parse_cli_args({"queue-release-worker", "--worker-id", "web-17", "--json"});
    expect(parsed.command == vt::CliCommand::QueueReleaseWorker,
           "command should release worker leases");
    expect(parsed.worker_id == "web-17", "worker id should parse");
    expect(parsed.json_output, "release worker should request JSON");
}

void test_parses_draining_worker() {
    const vt::CliParseResult parsed =
        vt::parse_cli_args({"queue-worker", "--drain", "--stages", "whole"});
    expect(parsed.worker_drain, "worker should drain matching queued work");
    expect(parsed.worker_stages == std::vector<std::string>{"whole"},
           "draining worker should lease whole tasks only");
}

void test_rejects_command_specific_queue_options() {
    bool json_worker_rejected = false;
    try {
        (void)vt::parse_cli_args({"queue-worker", "--json"});
    } catch (const std::invalid_argument&) {
        json_worker_rejected = true;
    }
    expect(json_worker_rejected, "JSON output should be limited to machine-readable commands");

    bool drain_status_rejected = false;
    try {
        (void)vt::parse_cli_args({"queue-status", "--drain"});
    } catch (const std::invalid_argument&) {
        drain_status_rejected = true;
    }
    expect(drain_status_rejected, "drain should be limited to queue workers");

    bool drain_once_rejected = false;
    try {
        (void)vt::parse_cli_args({"queue-worker", "--drain", "--once"});
    } catch (const std::invalid_argument&) {
        drain_once_rejected = true;
    }
    expect(drain_once_rejected, "a draining worker cannot also run once");

    bool missing_worker_id_rejected = false;
    try {
        (void)vt::parse_cli_args({"queue-release-worker"});
    } catch (const std::invalid_argument&) {
        missing_worker_id_rejected = true;
    }
    expect(missing_worker_id_rejected, "release worker should require an explicit worker ID");
}

}  // namespace

int main() {
    try {
        test_parses_fixture_workspace_resume_and_input();
        test_no_resume_overrides_default_resume();
        test_retranslation_disables_resume();
        test_export_ja_srt_is_opt_in();
        test_completed_audio_cleanup_is_on_by_default_with_opt_out();
        test_rejects_missing_input();
        test_help_parse();
        test_parses_real_runtime_options();
        test_rejects_unknown_translator_provider();
        test_whispercpp_is_the_only_supported_asr_backend();
        test_removed_hf_asr_inputs_are_rejected();
        test_rejects_unknown_asr_backend();
        test_queue_submit_parses();
        test_queue_endpoint_policy_and_worker_override_parse();
        test_rejects_invalid_or_misplaced_endpoint_policy_options();
        test_queue_submit_parses_complete_canonical_containment_contract();
        test_queue_submit_rejects_partial_or_non_whole_containment_contracts();
        test_queue_worker_parses_stage_filter();
        test_queue_workers_parses_active_window();
        test_parses_json_queue_status();
        test_rejects_invalid_or_non_machine_queue_status_paging();
        test_parses_queue_release_worker();
        test_parses_draining_worker();
        test_rejects_command_specific_queue_options();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
