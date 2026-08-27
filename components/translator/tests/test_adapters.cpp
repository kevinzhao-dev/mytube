#include "adapters.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_plans_ffmpeg_audio_extract_command() {
    vt::CommandSpec command = vt::plan_ffmpeg_audio_extract(
        "/clips/input video.mp4", "/workspace/audio.wav");

    expect(command.executable == "ffmpeg", "ffmpeg executable should be used");
    expect(command.args.size() == 12, "ffmpeg command should have expected args");
    expect(command.args[0] == "-y", "ffmpeg should overwrite generated audio");
    expect(command.args[1] == "-nostdin",
           "ffmpeg should not read job-control input from the terminal");
    expect(command.args[2] == "-i", "ffmpeg should provide input flag");
    expect(command.args[3] == "/clips/input video.mp4", "ffmpeg input should be preserved");
    expect(command.args[6] == "1", "ffmpeg should request mono audio");
    expect(command.args[8] == "16000", "ffmpeg should request 16kHz audio");
    expect(command.args[9] == "-acodec", "ffmpeg should set wav codec");
    expect(command.args[10] == "pcm_s16le", "ffmpeg should request PCM wav");
    expect(command.args[11] == "/workspace/audio.wav", "ffmpeg output should be preserved");
}

void test_plans_whispercpp_json_command() {
    vt::CommandSpec command = vt::plan_whispercpp_asr({
        "/usr/local/bin/whisper-cli",
        "/models/ggml-large-v3-turbo.bin",
        "/workspace/audio.wav",
        "/workspace/asr",
        "ja",
    });

    expect(command.executable == "/usr/local/bin/whisper-cli", "whisper executable should match");
    expect(command.args[0] == "-m", "whisper model flag should be first");
    expect(command.args[1] == "/models/ggml-large-v3-turbo.bin", "whisper model should match");
    expect(command.args[3] == "/workspace/audio.wav", "whisper audio should match");
    expect(command.args[5] == "ja", "whisper language should be Japanese");
    expect(command.args[6] == "-mc", "whisper should cap retained text context");
    expect(command.args[7] == "0", "whisper should disable retained text context");
    expect(command.args[8] == "-oj", "whisper should request JSON output");
    expect(command.args[10] == "/workspace/asr", "whisper output prefix should match");
}

void test_plans_translator_endpoints() {
    vt::TranslatorEndpoint ollama = vt::plan_ollama_translator("qwen3.8:27b");
    expect(ollama.provider == vt::TranslatorProvider::Ollama, "provider should be Ollama");
    expect(ollama.base_url == "http://127.0.0.1:11434/v1", "Ollama base URL should default");
    expect(ollama.model == "qwen3.8:27b", "Ollama model should match");

    vt::TranslatorEndpoint llama = vt::plan_llamacpp_translator("qwen-translation-27b");
    expect(llama.provider == vt::TranslatorProvider::LlamaCpp, "provider should be llama.cpp");
    expect(llama.base_url == "http://127.0.0.1:8080/v1", "llama.cpp base URL should default");
    expect(llama.model == "qwen-translation-27b", "llama.cpp model should match");
}

void test_renders_command_for_logs_with_quotes() {
    vt::CommandSpec command = vt::plan_ffmpeg_audio_extract(
        "/clips/input video.mp4", "/workspace/audio.wav");

    const std::string rendered = vt::render_command_for_log(command);
    expect(rendered.find("'/clips/input video.mp4'") != std::string::npos,
           "rendered command should quote args with spaces");
}

}  // namespace

int main() {
    try {
        test_plans_ffmpeg_audio_extract_command();
        test_plans_whispercpp_json_command();
        test_plans_translator_endpoints();
        test_renders_command_for_logs_with_quotes();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
