#include "audio_extractor.h"

#include "process_runner.h"

#include <stdexcept>

namespace vt {

AudioExtractionResult extract_audio_with_ffmpeg(const std::filesystem::path& ffmpeg_executable,
                                                const std::filesystem::path& input_mp4,
                                                const std::filesystem::path& output_wav,
                                                const CancellationCheck& cancellation_requested,
                                                int input_file_descriptor) {
    const std::filesystem::path ffmpeg_input =
        input_file_descriptor >= 0 ? std::filesystem::path("/dev/fd/0") : input_mp4;
    CommandSpec command = plan_ffmpeg_audio_extract(ffmpeg_input, output_wav);
    command.executable = ffmpeg_executable.string();
    command.stdin_fd = input_file_descriptor;

    ProcessResult process = run_process(command, cancellation_requested);
    if (process.exit_code != 0) {
        throw std::runtime_error("ffmpeg audio extraction failed with exit " +
                                 std::to_string(process.exit_code) + ": " + process.stderr_text);
    }
    if (!std::filesystem::exists(output_wav) || !std::filesystem::is_regular_file(output_wav)) {
        throw std::runtime_error("ffmpeg audio extraction did not create output: " +
                                 output_wav.string());
    }

    return AudioExtractionResult{command, output_wav};
}

}  // namespace vt
