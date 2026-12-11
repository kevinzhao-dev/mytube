#pragma once

#include "adapters.h"
#include "path_plan.h"

#include <filesystem>
#include <stdexcept>
#include <string>

namespace vt {

class SubtitleDestinationExists : public std::runtime_error {
public:
    explicit SubtitleDestinationExists(const std::filesystem::path& path)
        : std::runtime_error("subtitle destination already exists: " + path.string()) {}
};

enum class AsrBackend {
    WhisperCpp,
};

struct RunOptions {
    std::filesystem::path input_path;
    int input_file_descriptor = -1;
    std::filesystem::path workspace_root;
    bool fixture = false;
    bool resume = true;
    bool retranslate = false;
    bool export_ja_srt = false;
    bool cleanup_completed_audio = true;
    AsrBackend asr_backend = AsrBackend::WhisperCpp;
    std::filesystem::path ffmpeg_executable = "ffmpeg";
    std::filesystem::path whisper_executable = "whisper-cli";
    std::filesystem::path whisper_model;
    std::filesystem::path curl_executable = "curl";
    TranslatorEndpoint translator_endpoint = plan_ollama_translator("qwen3.8:27b");
    CancellationCheck cancellation_requested;
    bool preserve_existing_srt = false;
    std::filesystem::path zh_srt_path_override;
    std::filesystem::path ja_srt_path_override;
};

struct RunResult {
    PathPlan plan;
};

PathPlan prepare_pipeline_workspace(const RunOptions& options);
void run_audio_stage(const RunOptions& options, const PathPlan& plan);
void run_asr_stage(const RunOptions& options, const PathPlan& plan);
void run_translate_stage(const RunOptions& options, const PathPlan& plan);
void run_export_stage(const RunOptions& options, const PathPlan& plan);

RunResult run_pipeline(const RunOptions& options);

}  // namespace vt
