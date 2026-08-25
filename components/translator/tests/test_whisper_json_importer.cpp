#include "whisper_json_importer.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_imports_whisper_json_segments() {
    const std::string body = R"json(
{
  "result": {"language": "ja"},
  "transcription": [
    {
      "timestamps": {"from": "00:00:01.000", "to": "00:00:02.500"},
      "offsets": {"from": 1000, "to": 2500},
      "text": " こんにちは"
    },
    {
      "timestamps": {"from": "00:00:03.000", "to": "00:00:04.250"},
      "offsets": {"from": 3000, "to": 4250},
      "text": "大丈夫？"
    }
  ]
}
)json";

    std::vector<vt::JsonlSegment> segments =
        vt::import_whisper_json_segments(body, "whispercpp-large-v3");

    expect(segments.size() == 2, "two whisper segments should import");
    expect(segments[0].id == "seg_000001", "first id should be deterministic");
    expect(segments[0].start_ms == 1000, "first start offset should import");
    expect(segments[0].end_ms == 2500, "first end offset should import");
    expect(segments[0].source_lang == "ja", "source language should be Japanese");
    expect(segments[0].source_text == u8"こんにちは", "text should be trimmed");
    expect(segments[0].target_lang == "zh-TW", "target language should default to zh-TW");
    expect(segments[0].asr_backend == "whispercpp-large-v3", "ASR backend should be recorded");
    expect(segments[1].source_text == u8"大丈夫？", "second text should import");
}

void test_imports_escaped_text() {
    const std::string body = R"json(
{
  "transcription": [
    {
      "offsets": {"from": 10, "to": 20},
      "text": "quote: \"はい\"\\path"
    }
  ]
}
)json";

    std::vector<vt::JsonlSegment> segments = vt::import_whisper_json_segments(body, "whispercpp");

    expect(segments.size() == 1, "escaped segment should import");
    expect(segments[0].source_text == "quote: \"はい\"\\path", "escapes should decode");
}

void test_replaces_invalid_utf8_text() {
    const std::string body =
        std::string("{\"transcription\":[{\"offsets\":{\"from\":10,\"to\":20},\"text\":\"") +
        u8"寝" + std::string("\xe5\xaf", 2) + "\"}]}";

    std::vector<vt::JsonlSegment> segments = vt::import_whisper_json_segments(body, "whispercpp");

    expect(segments.size() == 1, "invalid UTF-8 segment should import");
    expect(segments[0].source_text == std::string(u8"寝") + std::string("\xef\xbf\xbd", 3),
           "invalid UTF-8 should be replaced in imported whisper text");
}

void test_rejects_missing_transcription_array() {
    bool rejected = false;
    try {
        (void)vt::import_whisper_json_segments("{}", "whispercpp");
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    expect(rejected, "missing transcription array should be rejected");
}

}  // namespace

int main() {
    try {
        test_imports_whisper_json_segments();
        test_imports_escaped_text();
        test_replaces_invalid_utf8_text();
        test_rejects_missing_transcription_array();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
