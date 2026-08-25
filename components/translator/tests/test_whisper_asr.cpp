#include "jsonl_segments.h"
#include "whisper_asr.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_whisper_asr_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    out << body;
}

void write_fake_whisper(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\n"
        << "  \"transcription\": [\n"
        << "    {\"offsets\": {\"from\": 1000, \"to\": 2000}, \"text\": \"こんにちは\"}\n"
        << "  ]\n"
        << "}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_failing_whisper(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf 'whisper failed' >&2\n"
        << "exit 5\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_runs_whisper_and_writes_asr_jsonl() {
    fs::path dir = make_case_dir();
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path model = dir / "model.bin";
    fs::path audio = dir / "audio.wav";
    fs::path output_prefix = dir / "whisper-output";
    fs::path jsonl = dir / "asr.ja.jsonl";
    write_fake_whisper(fake_whisper);
    write_file(model, "model");
    write_file(audio, "audio");

    vt::WhisperAsrResult result = vt::run_whispercpp_asr(
        {fake_whisper, model, audio, output_prefix, "ja"}, jsonl, "whispercpp-fixture");

    expect(result.command.executable == fake_whisper.string(), "fake whisper should be used");
    expect(result.segments.size() == 1, "one segment should be imported");
    expect(result.segments[0].source_text == u8"こんにちは", "ASR text should import");
    expect(fs::exists(jsonl), "ASR JSONL should be written");
    expect(vt::read_segments_jsonl(jsonl).size() == 1, "ASR JSONL should be readable");
}

void test_throws_when_whisper_fails() {
    fs::path dir = make_case_dir();
    fs::path fake_whisper = dir / "fake-whisper";
    write_failing_whisper(fake_whisper);

    bool rejected = false;
    try {
        (void)vt::run_whispercpp_asr({fake_whisper, "model.bin", "audio.wav", dir / "out", "ja"},
                                     dir / "asr.ja.jsonl",
                                     "whispercpp");
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find("whisper failed") != std::string::npos;
    }

    expect(rejected, "whisper stderr should be included in failure");
}

}  // namespace

int main() {
    try {
        test_runs_whisper_and_writes_asr_jsonl();
        test_throws_when_whisper_fails();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
