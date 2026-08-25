#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace vt {

using CancellationCheck = std::function<bool()>;

struct CommandSpec {
    std::string executable;
    std::vector<std::string> args;
    int stdin_fd = -1;
};

struct WhisperCppOptions {
    std::filesystem::path executable;
    std::filesystem::path model_path;
    std::filesystem::path audio_path;
    std::filesystem::path output_prefix;
    std::string language = "ja";
};

enum class TranslatorProvider {
    Ollama,
    LlamaCpp,
};

struct TranslatorEndpoint {
    TranslatorProvider provider;
    std::string base_url;
    std::string model;
};

CommandSpec plan_ffmpeg_audio_extract(const std::filesystem::path& input_mp4,
                                      const std::filesystem::path& output_wav);

CommandSpec plan_whispercpp_asr(const WhisperCppOptions& options);

TranslatorEndpoint plan_ollama_translator(const std::string& model);

TranslatorEndpoint plan_llamacpp_translator(const std::string& model);

std::string render_command_for_log(const CommandSpec& command);

}  // namespace vt
