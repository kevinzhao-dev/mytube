#include "path_plan.h"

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
    fs::path dir = fs::temp_directory_path() / "video_translator_path_plan_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    out << body;
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_outputs_are_next_to_input() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "sample video.mp4";
    fs::path workspace = dir / "translate-output";
    write_file(input, "fake mp4 bytes");

    vt::PathPlan plan = vt::create_path_plan(input, workspace);

    expect(plan.input_path == input, "input path should be preserved");
    expect(plan.zh_srt_path == dir / "sample video.srt", "zh-TW SRT should use same stem");
    expect(plan.ja_srt_path == dir / "sample video.ja.srt", "Japanese SRT should use .ja suffix");
    expect(plan.workspace_dir.parent_path() == workspace, "workspace should be under requested root");
    expect(plan.job_db_path == plan.workspace_dir / "job.sqlite", "job DB should live inside workspace");
}

void test_slug_handles_unicode_and_special_characters() {
    fs::path dir = make_case_dir();
    fs::path input = dir / u8"FC2 PPV 顔出し！ ** clip.mp4";
    fs::path workspace = dir / "translate-output";
    write_file(input, "same content");

    vt::PathPlan plan = vt::create_path_plan(input, workspace);

    expect(plan.slug.find("FC2-PPV") == 0, "slug should preserve readable ASCII tokens");
    expect(plan.workspace_dir.filename().string().find(plan.content_hash) != std::string::npos,
           "workspace name should include content hash");
}

void test_content_hash_is_stable_for_same_bytes() {
    fs::path dir = make_case_dir();
    fs::path workspace = dir / "translate-output";
    fs::path a = dir / "a.mp4";
    fs::path b = dir / "b.mp4";
    write_file(a, "identical bytes");
    write_file(b, "identical bytes");

    vt::PathPlan first = vt::create_path_plan(a, workspace);
    vt::PathPlan second = vt::create_path_plan(b, workspace);

    expect(first.content_hash == second.content_hash, "same bytes should get same content hash");
}

void test_descriptor_backed_plan_hashes_the_pinned_input() {
    const fs::path dir = make_case_dir();
    const fs::path input = dir / "sample.mp4";
    const fs::path moved = dir / "captured.mp4";
    const fs::path workspace = dir / "translate-output";
    write_file(input, "captured bytes");
    const std::string expected_hash = vt::file_content_hash(input);
    const int input_fd = ::open(input.c_str(), O_RDONLY | O_CLOEXEC);
    expect(input_fd >= 0, "test input descriptor should open");
    fs::rename(input, moved);
    write_file(input, "redirected bytes");

    const vt::PathPlan plan = vt::create_path_plan(input, workspace, input_fd);
    (void)::close(input_fd);

    expect(plan.content_hash == expected_hash,
           "descriptor-backed plans must hash the pinned input, not a replacement path");
}

void test_rejects_missing_or_non_mp4_input() {
    fs::path dir = make_case_dir();
    fs::path workspace = dir / "translate-output";
    fs::path txt = dir / "sample.txt";
    write_file(txt, "not mp4");

    bool rejected_txt = false;
    try {
        (void)vt::create_path_plan(txt, workspace);
    } catch (const std::invalid_argument&) {
        rejected_txt = true;
    }
    expect(rejected_txt, "non-mp4 input should be rejected");

    bool rejected_missing = false;
    try {
        (void)vt::create_path_plan(dir / "missing.mp4", workspace);
    } catch (const std::invalid_argument&) {
        rejected_missing = true;
    }
    expect(rejected_missing, "missing mp4 input should be rejected");
}

}  // namespace

int main() {
    try {
        test_outputs_are_next_to_input();
        test_slug_handles_unicode_and_special_characters();
        test_content_hash_is_stable_for_same_bytes();
        test_descriptor_backed_plan_hashes_the_pinned_input();
        test_rejects_missing_or_non_mp4_input();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
