#pragma once

#include "jsonl_segments.h"

#include <string>
#include <vector>

namespace vt {

std::vector<JsonlSegment> import_whisper_json_segments(const std::string& body,
                                                       const std::string& asr_backend);

}  // namespace vt
