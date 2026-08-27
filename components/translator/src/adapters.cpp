#include "adapters.h"

#include <sstream>

namespace vt {
namespace {

std::string shell_quote(const std::string& value) {
    if (value.empty()) {
        return "''";
    }

    bool needs_quote = false;
    for (char ch : value) {
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '/' || ch == '.' ||
              ch == '_' || ch == '-' || ch == ':')) {
            needs_quote = true;
            break;
        }
    }

    if (!needs_quote) {
        return value;
    }

    std::string out = "'";
    for (char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

}  // namespace

CommandSpec plan_ffmpeg_audio_extract(const std::filesystem::path& input_mp4,
                                      const std::filesystem::path& output_wav) {
    return CommandSpec{
        "ffmpeg",
        {
            "-y",
            "-nostdin",
            "-i",
            input_mp4.string(),
            "-vn",
            "-ac",
            "1",
            "-ar",
            "16000",
            "-acodec",
            "pcm_s16le",
            output_wav.string(),
        },
    };
}

CommandSpec plan_whispercpp_asr(const WhisperCppOptions& options) {
    return CommandSpec{
        options.executable.string(),
        {
            "-m",
            options.model_path.string(),
            "-f",
            options.audio_path.string(),
            "-l",
            options.language,
            "-mc",
            "0",
            "-oj",
            "-of",
            options.output_prefix.string(),
        },
    };
}

TranslatorEndpoint plan_ollama_translator(const std::string& model) {
    return TranslatorEndpoint{
        TranslatorProvider::Ollama,
        "http://127.0.0.1:11434/v1",
        model,
    };
}

TranslatorEndpoint plan_llamacpp_translator(const std::string& model) {
    return TranslatorEndpoint{
        TranslatorProvider::LlamaCpp,
        "http://127.0.0.1:8080/v1",
        model,
    };
}

std::string render_command_for_log(const CommandSpec& command) {
    std::ostringstream out;
    out << shell_quote(command.executable);
    for (const std::string& arg : command.args) {
        out << ' ' << shell_quote(arg);
    }
    return out.str();
}

}  // namespace vt
