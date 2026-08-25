#pragma once

#include "subtitle_segment.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace vt {

std::string format_srt_timestamp(std::int64_t milliseconds);

std::string render_srt(const std::vector<SubtitleSegment>& segments);

void write_srt_atomic(const std::filesystem::path& target,
                      const std::vector<SubtitleSegment>& segments);

bool write_srt_atomic_if_absent(const std::filesystem::path& target,
                                const std::vector<SubtitleSegment>& segments);

}  // namespace vt
