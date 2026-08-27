#include "audio_extractor.h"

#include <fcntl.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_audio_extractor_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    out << body;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_success_ffmpeg_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "last=''\n"
        << "for arg in \"$@\"; do last=\"$arg\"; done\n"
        << "printf 'wav bytes' > \"$last\"\n"
        << "exit 0\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_failure_ffmpeg_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf 'ffmpeg failed' >&2\n"
        << "exit 13\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_descriptor_reading_ffmpeg_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "input=''\n"
        << "previous=''\n"
        << "last=''\n"
        << "for arg in \"$@\"; do\n"
        << "  if [ \"$previous\" = '-i' ]; then input=\"$arg\"; fi\n"
        << "  previous=\"$arg\"\n"
        << "  last=\"$arg\"\n"
        << "done\n"
        << "/bin/cat \"$input\" > \"$last.source\"\n"
        << "printf 'wav bytes' > \"$last\"\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_extract_audio_runs_ffmpeg_and_requires_output() {
    fs::path dir = make_case_dir();
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path input = dir / "input.mp4";
    fs::path output = dir / "audio.wav";
    write_success_ffmpeg_script(fake_ffmpeg);
    write_file(input, "fake mp4");

    vt::AudioExtractionResult result = vt::extract_audio_with_ffmpeg(fake_ffmpeg, input, output);

    expect(result.command.executable == fake_ffmpeg.string(), "fake ffmpeg should be used");
    expect(fs::exists(output), "audio output should be created");
    expect(read_file(output) == "wav bytes", "audio output should contain fake bytes");
}

void test_extract_audio_throws_on_nonzero_ffmpeg() {
    fs::path dir = make_case_dir();
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path input = dir / "input.mp4";
    fs::path output = dir / "audio.wav";
    write_failure_ffmpeg_script(fake_ffmpeg);
    write_file(input, "fake mp4");

    bool rejected = false;
    try {
        (void)vt::extract_audio_with_ffmpeg(fake_ffmpeg, input, output);
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find("ffmpeg failed") != std::string::npos;
    }

    expect(rejected, "ffmpeg stderr should be included in failure");
}

void test_extract_audio_reads_from_a_pinned_input_descriptor() {
    const fs::path dir = make_case_dir();
    const fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    const fs::path input = dir / "input.mp4";
    const fs::path moved = dir / "captured.mp4";
    const fs::path output = dir / "audio.wav";
    write_descriptor_reading_ffmpeg_script(fake_ffmpeg);
    write_file(input, "captured bytes");
    const int input_fd = ::open(input.c_str(), O_RDONLY | O_CLOEXEC);
    expect(input_fd >= 0, "test input descriptor should open");
    fs::rename(input, moved);
    write_file(input, "redirected bytes");

    const vt::AudioExtractionResult result = vt::extract_audio_with_ffmpeg(
        fake_ffmpeg, input, output, {}, input_fd);
    (void)::close(input_fd);

    expect(read_file(output.string() + ".source") == "captured bytes",
           "ffmpeg must read the pinned descriptor rather than the replacement path");
    expect(result.command.stdin_fd == input_fd,
           "the planned ffmpeg command should retain the pinned descriptor");
    expect(result.command.args.at(3) == "/dev/fd/0",
           "ffmpeg should receive its pinned input through child stdin");
}

}  // namespace

int main() {
    try {
        test_extract_audio_runs_ffmpeg_and_requires_output();
        test_extract_audio_throws_on_nonzero_ffmpeg();
        test_extract_audio_reads_from_a_pinned_input_descriptor();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
