#include "jsonl_segments.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_jsonl_segments_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

vt::JsonlSegment make_segment(std::string id,
                              std::int64_t start_ms,
                              std::int64_t end_ms,
                              std::string source_text,
                              std::string target_text) {
    vt::JsonlSegment segment;
    segment.id = std::move(id);
    segment.start_ms = start_ms;
    segment.end_ms = end_ms;
    segment.source_lang = "ja";
    segment.source_text = std::move(source_text);
    segment.target_lang = "zh-TW";
    segment.target_text = std::move(target_text);
    segment.asr_backend = "fixture-asr";
    segment.translator_backend = "fixture-translator";
    segment.attempt = 2;
    return segment;
}

void test_jsonl_round_trip_preserves_segments() {
    fs::path dir = make_case_dir();
    fs::path path = dir / "segments.jsonl";
    std::vector<vt::JsonlSegment> segments = {
        make_segment("seg_000001", 1000, 2400, u8"大丈夫？", u8"還好嗎？"),
        make_segment("seg_000002", 2500, 4800, "quote: \"hello\"\nnext", u8"引號與換行"),
    };
    segments[0].speaker = "SPEAKER_00";

    vt::write_segments_jsonl(path, segments);
    std::vector<vt::JsonlSegment> loaded = vt::read_segments_jsonl(path);

    expect(loaded.size() == 2, "two JSONL segments should round-trip");
    expect(loaded[0].id == "seg_000001", "id should round-trip");
    expect(loaded[0].speaker.has_value() && *loaded[0].speaker == "SPEAKER_00",
           "speaker should round-trip");
    expect(loaded[0].source_text == u8"大丈夫？", "Japanese text should round-trip");
    expect(loaded[0].target_text == u8"還好嗎？", "Traditional Chinese text should round-trip");
    expect(loaded[1].source_text == "quote: \"hello\"\nnext",
           "escaped quote and newline should round-trip");
    expect(loaded[1].attempt == 2, "attempt should round-trip");
}

void test_jsonl_writer_outputs_one_object_per_line() {
    fs::path dir = make_case_dir();
    fs::path path = dir / "segments.jsonl";
    std::vector<vt::JsonlSegment> segments = {
        make_segment("seg_000001", 0, 1000, "a", "b"),
        make_segment("seg_000002", 1000, 2000, "c", "d"),
    };

    vt::write_segments_jsonl(path, segments);
    const std::string body = read_file(path);

    expect(body.find('\n') != std::string::npos, "JSONL should contain newlines");
    expect(body.find("\"speaker\":null") != std::string::npos,
           "empty speaker should be serialized as null");
}

void test_jsonl_writer_replaces_invalid_utf8() {
    fs::path dir = make_case_dir();
    fs::path path = dir / "segments.jsonl";
    std::vector<vt::JsonlSegment> segments = {
        make_segment("seg_000001", 0, 1000,
                     std::string(u8"寝") + std::string("\xe5\xaf", 2), ""),
    };

    vt::write_segments_jsonl(path, segments);
    const std::string body = read_file(path);

    expect(body.find(std::string("\xe5\xaf\"", 3)) == std::string::npos,
           "JSONL should not contain truncated UTF-8 before the closing quote");
    expect(body.find(std::string("\xef\xbf\xbd", 3)) != std::string::npos,
           "invalid UTF-8 should be replaced before writing JSONL");
}

}  // namespace

int main() {
    try {
        test_jsonl_round_trip_preserves_segments();
        test_jsonl_writer_outputs_one_object_per_line();
        test_jsonl_writer_replaces_invalid_utf8();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
