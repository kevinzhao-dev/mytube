#pragma once

#include <cstdint>
#include <string>

namespace vt {

struct SubtitleSegment {
    std::string id;
    std::int64_t start_ms;
    std::int64_t end_ms;
    std::string text;
};

}  // namespace vt
