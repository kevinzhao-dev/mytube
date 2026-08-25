#pragma once

#include "adapters.h"

#include <filesystem>

namespace vt {

struct AudioExtractionResult {
    CommandSpec command;
    std::filesystem::path audio_path;
};

AudioExtractionResult extract_audio_with_ffmpeg(const std::filesystem::path& ffmpeg_executable,
                                                const std::filesystem::path& input_mp4,
                                                const std::filesystem::path& output_wav,
                                                const CancellationCheck& cancellation_requested = {},
                                                int input_file_descriptor = -1);

}  // namespace vt
