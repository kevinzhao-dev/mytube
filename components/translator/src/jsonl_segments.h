#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vt {

struct JsonlSegment {
    std::string id;
    std::int64_t start_ms;
    std::int64_t end_ms;
    std::optional<std::string> speaker;
    std::string source_lang;
    std::string source_text;
    std::string target_lang;
    std::string target_text;
    std::string asr_backend;
    std::string translator_backend;
    int attempt;
};

std::string render_segment_jsonl_line(const JsonlSegment& segment);

void write_segments_jsonl(const std::filesystem::path& path,
                          const std::vector<JsonlSegment>& segments);

std::vector<JsonlSegment> read_segments_jsonl(const std::filesystem::path& path);

}  // namespace vt
