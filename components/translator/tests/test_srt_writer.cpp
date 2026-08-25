#include "atomic_write.h"
#include "srt_writer.h"
#include "subtitle_segment.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_srt_writer_test";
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

void test_formats_srt_timestamp() {
    expect(vt::format_srt_timestamp(0) == "00:00:00,000", "zero timestamp should format");
    expect(vt::format_srt_timestamp(3723456) == "01:02:03,456",
           "hour timestamp should format");
}

void test_renders_utf8_srt() {
    std::vector<vt::SubtitleSegment> segments = {
        {"seg_000001", 1000, 3500, u8"しょうがないな"},
        {"seg_000002", 4000, 5500, u8"真拿你沒辦法"},
    };

    const std::string rendered = vt::render_srt(segments);
    const std::string expected =
        "1\n"
        "00:00:01,000 --> 00:00:03,500\n"
        "しょうがないな\n"
        "\n"
        "2\n"
        "00:00:04,000 --> 00:00:05,500\n"
        "真拿你沒辦法\n"
        "\n";

    expect(rendered == expected, "rendered SRT should match expected UTF-8 output");
}

void test_rejects_overlapping_segments() {
    std::vector<vt::SubtitleSegment> segments = {
        {"seg_000001", 1000, 3000, "first"},
        {"seg_000002", 2500, 4000, "overlap"},
    };

    bool rejected = false;
    try {
        (void)vt::render_srt(segments);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }

    expect(rejected, "overlapping segments should be rejected");
}

void test_atomic_write_replaces_existing_file() {
    fs::path dir = make_case_dir();
    fs::path target = dir / "subtitle.srt";

    vt::atomic_write_text(target, "old");
    vt::atomic_write_text(target, "new subtitle body");

    expect(read_file(target) == "new subtitle body", "atomic write should replace existing body");
    expect(!fs::exists(target.string() + ".tmp"), "temporary file should not remain");
}

void test_atomic_copy_streams_binary_file_and_replaces_target() {
    fs::path dir = make_case_dir();
    fs::path source = dir / "source.bin";
    fs::path target = dir / "target.bin";
    const std::string body("binary\0checkpoint", 17);
    {
        std::ofstream output(source, std::ios::binary);
        output.write(body.data(), static_cast<std::streamsize>(body.size()));
    }
    vt::atomic_write_text(target, "old");

    vt::atomic_copy_file(source, target);

    expect(read_file(target) == body,
           "atomic copy should preserve binary content and replace the target");
}

void test_write_srt_atomic() {
    fs::path dir = make_case_dir();
    fs::path target = dir / "video.srt";
    std::vector<vt::SubtitleSegment> segments = {
        {"seg_000001", 0, 900, u8"測試字幕"},
    };

    vt::write_srt_atomic(target, segments);

    expect(read_file(target).find(u8"測試字幕") != std::string::npos,
           "SRT file should contain subtitle text");
}

}  // namespace

int main() {
    try {
        test_formats_srt_timestamp();
        test_renders_utf8_srt();
        test_rejects_overlapping_segments();
        test_atomic_write_replaces_existing_file();
        test_atomic_copy_streams_binary_file_and_replaces_target();
        test_write_srt_atomic();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
