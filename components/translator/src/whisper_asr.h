#pragma once

#include "adapters.h"
#include "jsonl_segments.h"

#include <filesystem>
#include <string>
#include <vector>

namespace vt {

struct WhisperAsrResult {
    CommandSpec command;
    std::filesystem::path whisper_json_path;
    std::filesystem::path jsonl_path;
    std::vector<JsonlSegment> segments;
};

WhisperAsrResult run_whispercpp_asr(const WhisperCppOptions& options,
                                    const std::filesystem::path& output_jsonl,
                                    const std::string& asr_backend_name,
                                    const CancellationCheck& cancellation_requested = {});

}  // namespace vt
