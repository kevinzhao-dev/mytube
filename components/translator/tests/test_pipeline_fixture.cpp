#include "job_db.h"
#include "jsonl_segments.h"
#include "pipeline.h"
#include "process_runner.h"
#include "queue_db.h"

#include <sqlite3.h>

#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

void expect(bool condition, const std::string& message);

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_pipeline_fixture_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    out << body;
}

void write_many_workspace_files(const fs::path& directory, int file_count) {
    fs::create_directories(directory);
    for (int index = 0; index < file_count; ++index) {
        write_file(directory / ("request-" + std::to_string(index) + ".json"),
                   "{\"checkpoint\":true}\n");
    }
}

void write_success_ffmpeg_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "last=''\n"
        << "for arg in \"$@\"; do last=\"$arg\"; done\n"
        << "printf 'wav bytes' > \"$last\"\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_input_swapping_ffmpeg_script(
    const fs::path& script,
    const fs::path& original_parent,
    const fs::path& moved_parent,
    const fs::path& redirect_parent,
    const fs::path& bytes_read_marker) {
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
        << "/bin/mv '" << original_parent.string() << "' '"
        << moved_parent.string() << "'\n"
        << "/bin/ln -s '" << redirect_parent.string() << "' '"
        << original_parent.string() << "'\n"
        << "/bin/cat \"$input\" > '" << bytes_read_marker.string() << "'\n"
        << "printf 'wav bytes' > \"$last\"\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_blocking_replacement_ffmpeg_script(
    const fs::path& script,
    const fs::path& extraction_written) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "last=''\n"
        << "for arg in \"$@\"; do last=\"$arg\"; done\n"
        << "printf 'attempt replacement audio' > \"$last\"\n"
        << ": > '" << extraction_written.string() << "'\n"
        << "while :; do sleep 1; done\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_marker_checking_ffmpeg_script(const fs::path& script,
                                         const fs::path& marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "if [ ! -f '" << marker.string() << "' ]; then exit 44; fi\n"
        << "last=''\n"
        << "for arg in \"$@\"; do last=\"$arg\"; done\n"
        << "printf 'reusable wav bytes' > \"$last\"\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_counting_ffmpeg_script(const fs::path& script, const fs::path& counter_path) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "counter='" << counter_path.string() << "'\n"
        << "count=0\n"
        << "if [ -f \"$counter\" ]; then count=$(cat \"$counter\"); fi\n"
        << "count=$((count + 1))\n"
        << "printf '%s' \"$count\" > \"$counter\"\n"
        << "last=''\n"
        << "for arg in \"$@\"; do last=\"$arg\"; done\n"
        << "printf 'wav bytes' > \"$last\"\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_success_whisper_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\"transcription\":[{\"offsets\":{\"from\":1000,\"to\":2500},\"text\":\"こんにちは\"}]}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_reuse_checking_whisper_script(
    const fs::path& script,
    const fs::path& canonical_audio) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "audio=''\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-f' ]; then shift; audio=\"$1\"; fi\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "if [ ! \"$audio\" -ef '" << canonical_audio.string()
        << "' ]; then exit 45; fi\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\"transcription\":[{\"offsets\":{\"from\":1000,\"to\":2500},\"text\":\"こんにちは\"}]}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_private_audio_checking_whisper_script(
    const fs::path& script,
    const fs::path& canonical_audio) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "audio=''\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-f' ]; then shift; audio=\"$1\"; fi\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "if [ \"$audio\" -ef '" << canonical_audio.string()
        << "' ]; then exit 45; fi\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\"transcription\":[{\"offsets\":{\"from\":1000,\"to\":2500},\"text\":\"こんにちは\"}]}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_many_segments_whisper_script(const fs::path& script, int segment_count) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\"transcription\":[";
    for (int index = 0; index < segment_count; ++index) {
        if (index != 0) {
            out << ',';
        }
        const int start_ms = 1000 + index * 1000;
        out << "{\"offsets\":{\"from\":" << start_ms
            << ",\"to\":" << (start_ms + 700)
            << "},\"text\":\"こんにちは\"}";
    }
    out << "]}\nJSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_zero_duration_whisper_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "prefix=''\n"
        << "while [ $# -gt 0 ]; do\n"
        << "  if [ \"$1\" = '-of' ]; then shift; prefix=\"$1\"; fi\n"
        << "  shift\n"
        << "done\n"
        << "cat > \"${prefix}.json\" <<'JSON'\n"
        << "{\"transcription\":["
        << "{\"offsets\":{\"from\":1000,\"to\":2500},\"text\":\"こんにちは\"},"
        << "{\"offsets\":{\"from\":2500,\"to\":2500},\"text\":\"はい\"},"
        << "{\"offsets\":{\"from\":2600,\"to\":4000},\"text\":\"大丈夫？\"}"
        << "]}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_success_curl_script(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_recording_curl_script(const fs::path& script, const fs::path& argument_log) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$@\" >> '" << argument_log.string() << "'\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_slow_curl_script(const fs::path& script, const fs::path& started_marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << ": > '" << started_marker.string() << "'\n"
        << "sleep 0.30\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_cancellable_curl_script(const fs::path& script,
                                   const fs::path& started_marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << ": > '" << started_marker.string() << "'\n"
        << "while :; do :; done\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_term_ignoring_curl_script(const fs::path& script,
                                     const fs::path& pid_path,
                                     const fs::path& started_marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf '%s' \"$$\" > '" << pid_path.string() << "'\n"
        << ": > '" << started_marker.string() << "'\n"
        << "exec >/dev/null 2>/dev/null\n"
        << "trap '' TERM\n"
        << "while :; do :; done\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_late_subtitle_curl_script(const fs::path& script,
                                     const fs::path& subtitle_path) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf 'late user subtitle\\n' > '" << subtitle_path.string() << "'\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_parent_swap_curl_script(const fs::path& script,
                                   const fs::path& original_parent,
                                   const fs::path& moved_parent,
                                   const fs::path& swapped_marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "/bin/mv '" << original_parent.string() << "' '"
        << moved_parent.string() << "'\n"
        << "/bin/ln -s '" << moved_parent.string() << "' '"
        << original_parent.string() << "'\n"
        << ": > '" << swapped_marker.string() << "'\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void write_reclaim_race_curl_script(const fs::path& script,
                                    const fs::path& counter_path,
                                    const fs::path& stale_started_marker) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "counter='" << counter_path.string() << "'\n"
        << "count=0\n"
        << "if [ -f \"$counter\" ]; then count=$(cat \"$counter\"); fi\n"
        << "count=$((count + 1))\n"
        << "printf '%s' \"$count\" > \"$counter\"\n"
        << "if [ \"$count\" -eq 1 ]; then\n"
        << "  : > '" << stale_started_marker.string() << "'\n"
        << "  trap '' TERM\n"
        << "  while :; do :; done\n"
        << "fi\n"
        << "printf '{\"choices\":[{\"message\":{\"content\":\"替換完成\"}}]}'\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read |
                                fs::perms::owner_write);
}

void replace_task_owner(const fs::path& database_path,
                        const std::string& worker_id) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &db) == SQLITE_OK,
           "queue database should open for ownership-loss fixture");
    expect(sqlite3_busy_timeout(db, 5000) == SQLITE_OK,
           "ownership-loss fixture should wait for lease renewal transactions");
    sqlite3_stmt* statement = nullptr;
    expect(sqlite3_prepare_v2(
               db,
               "UPDATE queue_tasks SET worker_id = ?, leased_until_ms = "
               "(CAST(strftime('%s','now') AS INTEGER) * 1000) + 300000 "
               "WHERE status = 'running';",
               -1,
               &statement,
               nullptr) == SQLITE_OK,
           "ownership-loss update should prepare");
    sqlite3_bind_text(statement, 1, worker_id.c_str(), -1, SQLITE_TRANSIENT);
    expect(sqlite3_step(statement) == SQLITE_DONE,
           "ownership-loss update should execute");
    expect(sqlite3_changes(db) == 1,
           "ownership-loss fixture should replace one running owner");
    sqlite3_finalize(statement);
    expect(sqlite3_close(db) == SQLITE_OK,
           "queue database should close after ownership-loss fixture");
}

void requeue_running_task(const fs::path& database_path) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &db) == SQLITE_OK,
           "queue database should open for reclaim fixture");
    expect(sqlite3_busy_timeout(db, 5000) == SQLITE_OK,
           "reclaim fixture should wait for lease renewal transactions");
    expect(sqlite3_exec(
               db,
               "UPDATE queue_tasks SET status = 'queued', worker_id = NULL, "
               "leased_until_ms = 0 WHERE status = 'running';",
               nullptr,
               nullptr,
               nullptr) == SQLITE_OK,
           "reclaim fixture should requeue the running task");
    expect(sqlite3_changes(db) == 1,
           "reclaim fixture should requeue exactly one task");
    expect(sqlite3_close(db) == SQLITE_OK,
           "queue database should close after reclaim fixture");
}

void remove_translator_endpoint_policy(const fs::path& database_path) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &db) == SQLITE_OK,
           "queue database should open for legacy endpoint-policy fixture");
    expect(sqlite3_exec(
               db,
               "UPDATE queue_jobs SET options_json = "
               "json_remove(options_json, '$.translator_endpoint_policy');",
               nullptr,
               nullptr,
               nullptr) == SQLITE_OK,
           "legacy endpoint-policy fixture should remove the persisted policy");
    expect(sqlite3_close(db) == SQLITE_OK,
           "queue database should close after legacy endpoint-policy mutation");
}

void wait_for_file(const fs::path& path, const std::string& message) {
    for (int attempt = 0; attempt < 300; ++attempt) {
        if (fs::exists(path)) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error(message);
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

bool is_valid_json(const std::string& body) {
    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        sqlite3_close(db);
        throw std::runtime_error("failed to open SQLite JSON parser");
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT json_valid(?);", -1, &statement, nullptr) !=
        SQLITE_OK) {
        sqlite3_close(db);
        throw std::runtime_error("failed to prepare SQLite JSON parser");
    }
    sqlite3_bind_text(statement, 1, body.data(), static_cast<int>(body.size()), SQLITE_TRANSIENT);
    const bool valid =
        sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int(statement, 0) == 1;
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return valid;
}

std::string required_json_string_field(const std::string& body,
                                       const std::string& name) {
    const std::string prefix = "\"" + name + "\":\"";
    const std::size_t start = body.find(prefix);
    expect(start != std::string::npos, "JSON should contain string field " + name);
    const std::size_t value_start = start + prefix.size();
    const std::size_t end = body.find('"', value_start);
    expect(end != std::string::npos, "JSON string field should terminate: " + name);
    return body.substr(value_start, end - value_start);
}

bool has_event(const std::vector<vt::PerformanceEvent>& events,
               const std::string& kind,
               const std::string& name) {
    for (const vt::PerformanceEvent& event : events) {
        if (event.kind == kind && event.name == name) {
            return true;
        }
    }
    return false;
}

vt::ProcessResult run_video_translator(std::initializer_list<std::string> args) {
    vt::CommandSpec command;
    command.executable = VIDEO_TRANSLATOR_BINARY;
    for (const std::string& arg : args) {
        command.args.push_back(arg);
    }
    return vt::run_process(command);
}

vt::ProcessResult run_video_translator(const std::vector<std::string>& args) {
    vt::CommandSpec command;
    command.executable = VIDEO_TRANSLATOR_BINARY;
    command.args = args;
    return vt::run_process(command);
}

std::string filesystem_device(const fs::path& path) {
    struct stat info {};
    expect(::stat(path.c_str(), &info) == 0,
           "filesystem identity fixture should stat " + path.string());
    return std::to_string(static_cast<std::uintmax_t>(info.st_dev));
}

std::string filesystem_inode(const fs::path& path) {
    struct stat info {};
    expect(::stat(path.c_str(), &info) == 0,
           "filesystem identity fixture should stat " + path.string());
    return std::to_string(static_cast<std::uintmax_t>(info.st_ino));
}

vt::QueueContainmentContract capture_containment_contract(
    const fs::path& library_root,
    const fs::path& logical_input_path) {
    vt::QueueContainmentContract contract;
    contract.policy = vt::kCanonicalContainmentPolicy;
    contract.logical_input_path = fs::absolute(logical_input_path).lexically_normal().string();
    contract.permitted_library_root = fs::canonical(library_root).string();
    const fs::path canonical_input = fs::canonical(logical_input_path);
    contract.permitted_library_root_device =
        filesystem_device(contract.permitted_library_root);
    contract.permitted_library_root_inode =
        filesystem_inode(contract.permitted_library_root);
    contract.input_device = filesystem_device(canonical_input);
    contract.input_inode = filesystem_inode(canonical_input);
    return contract;
}

void append_containment_args(std::vector<std::string>& args,
                             const vt::QueueContainmentContract& contract) {
    args.insert(args.end(), {
        "--containment-policy", contract.policy,
        "--logical-input-path", contract.logical_input_path,
        "--permitted-library-root", contract.permitted_library_root,
        "--permitted-library-root-device", contract.permitted_library_root_device,
        "--permitted-library-root-inode", contract.permitted_library_root_inode,
        "--input-device", contract.input_device,
        "--input-inode", contract.input_inode,
    });
}

vt::ProcessResult submit_strict_fixture_job(
    const fs::path& workspace_root,
    const fs::path& canonical_input,
    const vt::QueueContainmentContract& contract,
    const std::vector<std::string>& extra_args = {}) {
    std::vector<std::string> args = {
        "queue-submit",
        "--fixture",
        "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole",
    };
    args.insert(args.end(), extra_args.begin(), extra_args.end());
    append_containment_args(args, contract);
    args.push_back(canonical_input.string());
    return run_video_translator(args);
}

std::string read_descriptor_bytes(int descriptor) {
    char buffer[128];
    const ssize_t count = ::pread(descriptor, buffer, sizeof(buffer), 0);
    expect(count >= 0, "pinned input fixture should read its descriptor");
    return std::string(buffer, static_cast<std::size_t>(count));
}

vt::ProcessResult run_video_translator_bounded(
    std::initializer_list<std::string> args,
    std::chrono::milliseconds timeout) {
    vt::CommandSpec command;
    command.executable = VIDEO_TRANSLATOR_BINARY;
    for (const std::string& arg : args) {
        command.args.push_back(arg);
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    return vt::run_process(command, [deadline] {
        return std::chrono::steady_clock::now() >= deadline;
    });
}

pid_t read_pid_file(const fs::path& path) {
    std::ifstream input(path);
    pid_t pid = -1;
    input >> pid;
    return pid;
}

std::pair<std::size_t, std::uintmax_t> count_named_files(
    const fs::path& root,
    const std::string& filename) {
    std::size_t count = 0;
    std::uintmax_t bytes = 0;
    if (!fs::is_directory(root)) {
        return {count, bytes};
    }
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file() && entry.path().filename() == filename) {
            ++count;
            bytes += entry.file_size();
        }
    }
    return {count, bytes};
}

std::size_t count_files_with_name_token(
    const fs::path& root,
    const std::string& token) {
    std::size_t count = 0;
    if (!fs::is_directory(root)) {
        return count;
    }
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file() &&
            entry.path().filename().string().find(token) != std::string::npos) {
            ++count;
        }
    }
    return count;
}

void test_fixture_pipeline_writes_expected_outputs_and_state() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "sample clip.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(input, "fake mp4 bytes");

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = true;
    options.resume = true;

    vt::RunResult result = vt::run_pipeline(options);

    expect(fs::exists(dir / "sample clip.srt"), "zh-TW SRT should be next to input");
    expect(!fs::exists(dir / "sample clip.ja.srt"),
           "Japanese SRT should not be exported by default");
    expect(fs::exists(result.plan.job_db_path), "job database should be created in workspace");
    expect(fs::exists(result.plan.workspace_dir / "artifacts" / "asr.ja.jsonl"),
           "ASR JSONL artifact should be created");
    expect(fs::exists(result.plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl"),
           "translation JSONL artifact should be created");

    expect(read_file(dir / "sample clip.srt").find(u8"你好") != std::string::npos,
           "zh-TW SRT should contain fixture translation");

    vt::JobDb db = vt::JobDb::open(result.plan.job_db_path);
    expect(db.stage_status("asr") == vt::StageStatus::Succeeded, "ASR stage should succeed");
    expect(db.stage_status("translate") == vt::StageStatus::Succeeded,
           "translate stage should succeed");
    expect(db.stage_status("export") == vt::StageStatus::Succeeded, "export stage should succeed");
    const std::vector<vt::PerformanceEvent> events = db.performance_events();
    expect(has_event(events, "stage", "asr"), "ASR stage event should be recorded");
    expect(has_event(events, "stage", "translate"), "translate stage event should be recorded");
    expect(has_event(events, "stage", "export"), "export stage event should be recorded");
    expect(has_event(events, "llm_segment", "chat_completion"),
           "LLM segment event should be recorded");
}

void test_fixture_pipeline_can_export_japanese_srt_when_requested() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "sample-ja.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(input, "fake mp4 bytes");

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = true;
    options.resume = true;
    options.export_ja_srt = true;

    vt::RunResult result = vt::run_pipeline(options);

    expect(fs::exists(result.plan.zh_srt_path), "zh-TW SRT should be exported");
    expect(fs::exists(result.plan.ja_srt_path), "Japanese SRT should be exported when requested");
    expect(read_file(result.plan.ja_srt_path).find(u8"こんにちは") != std::string::npos,
           "Japanese SRT should contain fixture ASR text");
}

void test_fixture_pipeline_can_resume_without_changing_outputs() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "resume.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(input, "fake mp4 bytes");

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = true;
    options.resume = true;

    (void)vt::run_pipeline(options);
    const std::string first_body = read_file(dir / "resume.srt");
    vt::RunResult second = vt::run_pipeline(options);
    const std::string second_body = read_file(dir / "resume.srt");

    expect(first_body == second_body, "resume should preserve subtitle output");
    expect(fs::exists(second.plan.workspace_dir / "job.sqlite"), "resume should reuse workspace");
}

void test_stage_handlers_run_fixture_pipeline_incrementally() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "stage-fixture.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(input, "fake mp4 bytes");

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = true;
    options.resume = true;

    vt::PathPlan plan = vt::prepare_pipeline_workspace(options);
    vt::run_audio_stage(options, plan);
    vt::run_asr_stage(options, plan);
    vt::run_translate_stage(options, plan);
    vt::run_export_stage(options, plan);

    expect(fs::exists(plan.zh_srt_path), "stage handlers should export SRT");
    expect(read_file(plan.zh_srt_path).find(u8"你好") != std::string::npos,
           "stage handlers should export translated fixture text");

    vt::JobDb db = vt::JobDb::open(plan.job_db_path);
    db.initialize();
    expect(db.stage_status("audio") == vt::StageStatus::Succeeded,
           "audio should succeed after explicit stages");
    expect(db.stage_status("asr") == vt::StageStatus::Succeeded,
           "ASR should succeed after explicit stages");
    expect(db.stage_status("translate") == vt::StageStatus::Succeeded,
           "translate should succeed after explicit stages");
    expect(db.stage_status("export") == vt::StageStatus::Succeeded,
           "export should succeed after explicit stages");
}

void test_stage_queue_worker_runs_fixture_pipeline_incrementally() {
    fs::path dir = make_case_dir();
    fs::path first_input = dir / "queued-stage-one.mp4";
    fs::path second_input = dir / "queued-stage-two.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(first_input, "fake mp4 bytes one");
    write_file(second_input, "fake mp4 bytes two");

    vt::ProcessResult first_submit = run_video_translator({
        "queue-submit",
        "--fixture",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "stage",
        first_input.string(),
    });
    expect(first_submit.exit_code == 0,
           "first queue submit should succeed: " + first_submit.stderr_text);

    vt::ProcessResult second_submit = run_video_translator({
        "queue-submit",
        "--fixture",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "stage",
        second_input.string(),
    });
    expect(second_submit.exit_code == 0,
           "second queue submit should succeed: " + second_submit.stderr_text);

    for (int index = 0; index < 8; ++index) {
        vt::ProcessResult worker = run_video_translator({
            "queue-worker",
            "--fixture",
            "--workspace-root",
            workspace_root.string(),
            "--worker-id",
            "fixture-worker",
            "--stages",
            "audio,asr,translate,export",
            "--once",
        });
        expect(worker.exit_code == 0, "queue worker should run one stage: " + worker.stderr_text);
    }

    expect(fs::exists(first_input.parent_path() / "queued-stage-one.srt"),
           "stage queue worker should export first SRT");
    expect(fs::exists(second_input.parent_path() / "queued-stage-two.srt"),
           "stage queue worker should export second SRT");
    vt::ProcessResult status = run_video_translator({
        "queue-status",
        "--workspace-root",
        workspace_root.string(),
    });
    expect(status.exit_code == 0, "queue status should succeed: " + status.stderr_text);
    const std::string& body = status.stdout_text;
    const std::size_t first = body.find("succeeded");
    expect(first != std::string::npos, "queue status should show first succeeded job");
    expect(body.find("succeeded", first + 1) != std::string::npos,
           "queue status should show second succeeded job");

    vt::ProcessResult workers = run_video_translator({
        "queue-workers",
        "--workspace-root",
        workspace_root.string(),
        "--active-within-ms",
        "60000",
    });
    expect(workers.exit_code == 0, "queue workers should succeed: " + workers.stderr_text);
    expect(workers.stdout_text.find("active_workers 1") != std::string::npos,
           "queue workers should show one active worker heartbeat");
    expect(workers.stdout_text.find("fixture-worker") != std::string::npos,
           "queue workers should show the worker ID");
}

void test_stage_queue_reuses_artifacts_and_cleans_attempt_generations() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "bounded-attempts.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "marker-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    const fs::path attempts_root = workspace_root / "_attempts";
    const fs::path abandoned_attempt = attempts_root / "task-1-lease-0";
    const fs::path current_attempt = attempts_root / "task-1-lease-1";
    const fs::path current_marker = current_attempt / "current-generation.marker";
    const fs::path other_task_attempt = attempts_root / "task-999-lease-1";
    write_file(input, "fake mp4 bytes");
    const vt::PathPlan plan = vt::create_path_plan(input, workspace_root);
    const fs::path abandoned_publication =
        plan.workspace_dir / ".audio.wav.publish-task-1-lease-0-audio";
    const fs::path other_task_publication =
        plan.workspace_dir / ".audio.wav.publish-task-999-lease-0-audio";
    write_file(fake_model, "fake model");
    fs::create_directories(abandoned_attempt);
    write_file(abandoned_attempt / "abandoned.marker", "old");
    fs::create_directories(current_attempt);
    write_file(current_marker, "active");
    fs::create_directories(other_task_attempt);
    write_file(other_task_attempt / "other.marker", "other task");
    fs::create_directories(plan.workspace_dir);
    write_file(abandoned_publication, "abandoned publication");
    write_file(other_task_publication, "other task publication");
    write_marker_checking_ffmpeg_script(fake_ffmpeg, current_marker);
    write_reuse_checking_whisper_script(
        fake_whisper, plan.workspace_dir / "audio.wav");
    write_success_curl_script(fake_curl);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "stage",
        "--keep-workspace-audio",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "bounded-attempt submit should succeed: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator_bounded({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "bounded-attempt-worker",
        "--stages",
        "audio,asr,translate,export",
        "--drain",
        "--poll-ms",
        "1",
    }, std::chrono::seconds(8));
    expect(worker.exit_code == 0,
           "stage drain should complete: " + worker.stderr_text);

    const auto [audio_count, audio_bytes] =
        count_named_files(workspace_root, "audio.wav");
    expect(audio_count == 1,
           "completed stage generations should retain only canonical audio.wav; found " +
               std::to_string(audio_count));
    expect(audio_bytes == fs::file_size(plan.workspace_dir / "audio.wav"),
           "attempt generations must not multiply retained audio bytes");
    expect(!fs::exists(abandoned_attempt),
           "a new lease should garbage-collect its abandoned older generation");
    expect(!fs::exists(current_attempt),
           "a completed lease should remove its current attempt root");
    expect(fs::is_regular_file(other_task_attempt / "other.marker"),
           "attempt cleanup must preserve another task's active generation");
    expect(!fs::exists(abandoned_publication),
           "a new lease should garbage-collect older staged publication files");
    expect(fs::is_regular_file(other_task_publication),
           "publication cleanup must preserve another task's staged file");
}

void test_stage_queue_no_resume_copies_audio_for_private_downstream_attempts() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "no-resume-stage.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "private-audio-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    const vt::PathPlan plan = vt::create_path_plan(input, workspace_root);
    write_success_ffmpeg_script(fake_ffmpeg);
    write_private_audio_checking_whisper_script(
        fake_whisper, plan.workspace_dir / "audio.wav");
    write_success_curl_script(fake_curl);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "stage",
        "--no-resume",
        "--keep-workspace-audio",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "no-resume stage submit should succeed: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator_bounded({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "no-resume-stage-worker",
        "--stages",
        "audio,asr,translate,export",
        "--drain",
        "--poll-ms",
        "1",
        "--max-attempts",
        "1",
    }, std::chrono::seconds(8));
    expect(worker.exit_code == 0,
           "no-resume stage worker should drain: " + worker.stderr_text);
    expect(fs::is_regular_file(plan.zh_srt_path),
           "no-resume stage ASR should consume a private audio copy and finish");
    expect(read_file(plan.workspace_dir / "audio.wav") == "wav bytes",
           "no-resume downstream stages should retain canonical audio bytes");
}

void test_whole_queue_drain_skips_existing_subtitle_and_reports_json() {
    fs::path dir = make_case_dir();
    fs::path first_video = dir / "first.mp4";
    fs::path second_video = dir / "second.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path existing_srt = first_video.parent_path() / "first.srt";
    write_file(first_video, "fake first mp4 bytes");
    write_file(second_video, "fake second mp4 bytes");

    for (const fs::path& input : {first_video, second_video}) {
        vt::ProcessResult submit = run_video_translator({
            "queue-submit",
            "--fixture",
            "--workspace-root",
            workspace_root.string(),
            "--queue-mode",
            "whole",
            input.string(),
        });
        expect(submit.exit_code == 0, "whole queue submit should succeed: " + submit.stderr_text);
    }

    write_file(existing_srt, "keep me");

    vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "drain-worker",
        "--stages",
        "whole",
        "--drain",
        "--poll-ms",
        "1",
    });
    expect(worker.exit_code == 0, "draining worker should succeed: " + worker.stderr_text);

    vt::ProcessResult status = run_video_translator({
        "queue-status",
        "--json",
        "--workspace-root",
        workspace_root.string(),
    });
    expect(status.exit_code == 0, "JSON queue status should succeed: " + status.stderr_text);
    const std::string& status_json = status.stdout_text;
    expect(status_json.find("\"jobs\":[") != std::string::npos,
           "JSON should contain the jobs array");
    expect(status_json.find("\"inputPath\":") != std::string::npos,
           "JSON should contain each job input path");
    expect(status_json.find("\"workspaceRoot\":") != std::string::npos,
           "JSON should contain each job workspace root");
    expect(status_json.find("\"disposition\":\"subtitle_exists\"") != std::string::npos,
           "JSON should report the skip disposition");
    expect(status_json.find("\"workerId\":") != std::string::npos,
           "JSON should contain task worker IDs");
    expect(status_json.find("\"availableAtMs\":") != std::string::npos,
           "JSON should contain task availability timestamps");
    expect(status_json.find("\"leasedUntilMs\":") != std::string::npos,
           "JSON should contain task lease timestamps");
    expect(read_file(existing_srt) == "keep me", "worker must not overwrite existing subtitle");
    expect(fs::exists(second_video.parent_path() / "second.srt"),
           "the next whole job should complete");

    vt::ProcessResult release = run_video_translator({
        "queue-release-worker",
        "--json",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "drain-worker",
    });
    expect(release.exit_code == 0, "release worker should succeed: " + release.stderr_text);
    expect(release.stdout_text == "{\"released\":0}\n",
           "release worker should return a stable JSON count");
}

void test_strict_whole_job_succeeds_and_reports_logical_and_canonical_paths() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path logical_root = dir / "library-link";
    const fs::path canonical_input = library_root / "clip.mp4";
    const fs::path logical_input = logical_root / "clip.mp4";
    const fs::path workspace_root = dir / "translate-output";
    fs::create_directories(library_root);
    write_file(canonical_input, "video");
    fs::create_directory_symlink(library_root, logical_root);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(logical_root, logical_input);

    const vt::ProcessResult submit = submit_strict_fixture_job(
        workspace_root, fs::canonical(logical_input), contract);
    expect(submit.exit_code == 0,
           "strict in-root submission should succeed: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root", workspace_root.string(),
        "--worker-id", "strict-success-worker",
        "--stages", "whole",
        "--once",
        "--max-attempts", "1",
    });
    expect(worker.exit_code == 0,
           "strict in-root worker should succeed: " + worker.stderr_text);
    expect(fs::is_regular_file(library_root / "clip.srt"),
           "strict in-root worker should publish next to the canonical input");

    const vt::ProcessResult status = run_video_translator({
        "queue-status", "--json", "--workspace-root", workspace_root.string(),
    });
    expect(status.exit_code == 0, "strict status should succeed");
    expect(status.stdout_text.find(
               "\"inputPath\":\"" + contract.logical_input_path + "\"") !=
               std::string::npos,
           "queue status should preserve the indexed logical path for UI mapping");
    expect(status.stdout_text.find(
               "\"canonicalInputPath\":\"" + fs::canonical(canonical_input).string() +
               "\"") != std::string::npos,
           "queue status should expose the canonical execution path separately");
    expect(status.stdout_text.find("\"containmentPolicy\":\"canonical-v1\"") !=
               std::string::npos,
           "queue status should identify strict jobs without changing legacy rows");
}

void test_strict_whole_job_skips_only_an_existing_regular_subtitle() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input = library_root / "regular-skip.mp4";
    const fs::path subtitle = library_root / "regular-skip.srt";
    const fs::path workspace_root = dir / "translate-output";
    fs::create_directories(library_root);
    write_file(input, "video");
    write_file(subtitle, "existing subtitle");
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);

    const vt::ProcessResult submit = submit_strict_fixture_job(
        workspace_root, fs::canonical(input), contract);
    expect(submit.exit_code == 0, "strict regular-subtitle fixture should enqueue");
    const vt::ProcessResult worker = run_video_translator({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "strict-regular-skip", "--stages", "whole",
        "--once", "--max-attempts", "1",
    });

    expect(worker.exit_code == 0,
           "an existing strict regular subtitle should remain a successful skip");
    expect(worker.stdout_text.find("skipped task") != std::string::npos,
           "a strict regular subtitle should report a skipped task");
    expect(read_file(subtitle) == "existing subtitle",
           "a strict regular subtitle must not be overwritten");
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();
    const vt::QueueJob job = queue.jobs().front();
    const vt::QueueTask task = queue.tasks_for_job(job.id).front();
    expect(job.status == "succeeded" && job.disposition == "subtitle_exists",
           "only the regular subtitle should produce subtitle_exists success");
    expect(task.status == "succeeded",
           "the regular-subtitle skip should complete its task");
    expect(!fs::exists(workspace_root / "_attempts"),
           "the regular-subtitle skip should not start a pipeline attempt");
}

void test_retranslation_recomputes_completed_results_and_preserves_subtitle_on_failure() {
    const fs::path dir = make_case_dir();
    const fs::path input = dir / "retranslate.mp4";
    const fs::path workspace = dir / "workspace";
    const fs::path ffmpeg = dir / "ffmpeg";
    const fs::path whisper = dir / "whisper";
    const fs::path curl = dir / "curl";
    const fs::path model = dir / "model.bin";
    write_file(input, "video");
    write_file(model, "model");
    write_success_ffmpeg_script(ffmpeg);
    write_success_whisper_script(whisper);
    write_success_curl_script(curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace;
    options.ffmpeg_executable = ffmpeg;
    options.whisper_executable = whisper;
    options.whisper_model = model;
    options.curl_executable = curl;
    const vt::PathPlan plan = vt::run_pipeline(options).plan;
    const std::string original = read_file(plan.zh_srt_path);
    expect(original.find(u8"你好") != std::string::npos, "initial translation should finish");

    // The next request must call the translator again, despite complete saved results.
    write_file(curl,
        "#!/bin/sh\nprintf '{\"choices\":[{\"message\":{\"content\":\"重新翻譯\"}}]}'\n");
    const vt::QueueContainmentContract contract = capture_containment_contract(dir, input);
    auto submit = [&]() {
        std::vector<std::string> args = {
            "queue-submit", "--queue-mode", "whole", "--retranslate",
            "--workspace-root", workspace.string(), "--ffmpeg", ffmpeg.string(),
            "--whisper-cli", whisper.string(), "--whisper-model", model.string(),
            "--curl", curl.string(),
        };
        append_containment_args(args, contract);
        args.push_back(fs::canonical(input).string());
        return run_video_translator(args);
    };
    auto work = [&]() {
        return run_video_translator({
            "queue-worker", "--workspace-root", workspace.string(),
            "--worker-id", "retranslate-worker", "--stages", "whole",
            "--once", "--max-attempts", "1",
        });
    };
    expect(submit().exit_code == 0, "retranslation should enqueue an existing subtitle");
    expect(read_file(plan.zh_srt_path) == original, "enqueue must preserve the old subtitle");
    const vt::ProcessResult success = work();
    expect(success.exit_code == 0, "retranslation should finish: " + success.stderr_text);
    const std::string replacement = read_file(plan.zh_srt_path);
    expect(replacement.find(u8"重新翻譯") != std::string::npos,
           "retranslation must recompute rather than reuse the saved translation");

    write_file(curl, "#!/bin/sh\nexit 7\n");
    expect(submit().exit_code == 0, "another retranslation should enqueue");
    const vt::ProcessResult failure = work();
    expect(failure.exit_code != 0, "translator failure should fail the queued task");
    expect(read_file(plan.zh_srt_path) == replacement, "failed retranslation must preserve existing subtitles");
}

void test_strict_whole_job_rejects_non_regular_adjacent_subtitle_entries() {
    const std::vector<std::string> kinds = {
        "directory", "fifo", "dangling-symlink", "outside-file-symlink"};
    std::string failures;

    for (const std::string& kind : kinds) {
        try {
            const fs::path dir = fs::temp_directory_path() /
                                 ("video_translator_non_regular_subtitle_" + kind);
            fs::remove_all(dir);
            const fs::path library_root = dir / "library";
            const fs::path input = library_root / "clip.mp4";
            const fs::path subtitle = library_root / "clip.srt";
            const fs::path workspace_root = dir / "translate-output";
            const fs::path outside_target = dir / "outside-target.srt";
            const fs::path dangling_target = dir / "missing-target.srt";
            fs::create_directories(library_root);
            write_file(input, "video");

            if (kind == "directory") {
                fs::create_directory(subtitle);
                write_file(subtitle / "marker", "preserve directory");
            } else if (kind == "fifo") {
                expect(::mkfifo(subtitle.c_str(), 0600) == 0,
                       "FIFO subtitle fixture should be created");
            } else if (kind == "dangling-symlink") {
                fs::create_symlink(dangling_target, subtitle);
            } else {
                write_file(outside_target, "outside bytes");
                fs::create_symlink(outside_target, subtitle);
            }

            struct stat before {};
            expect(::lstat(subtitle.c_str(), &before) == 0,
                   kind + " fixture should have an adjacent entry");
            const vt::QueueContainmentContract contract =
                capture_containment_contract(library_root, input);
            const vt::ProcessResult submit = submit_strict_fixture_job(
                workspace_root, fs::canonical(input), contract);
            expect(submit.exit_code == 0, kind + " fixture should enqueue");

            const vt::ProcessResult worker = run_video_translator({
                "queue-worker", "--workspace-root", workspace_root.string(),
                "--worker-id", "strict-conflict-" + kind, "--stages", "whole",
                "--once", "--max-attempts", "1",
            });

            expect(worker.exit_code != 0,
                   kind + " must fail instead of reporting subtitle_exists");
            expect(worker.stderr_text.find("containment:output_conflict:") !=
                       std::string::npos,
                   kind + " must report the stable output-conflict category");
            expect(worker.stdout_text.find("skipped task") == std::string::npos,
                   kind + " must not report a successful skip");

            vt::QueueDb queue =
                vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
            queue.initialize();
            const vt::QueueJob job = queue.jobs().front();
            const vt::QueueTask task = queue.tasks_for_job(job.id).front();
            expect(job.status == "failed" && job.disposition != "subtitle_exists",
                   kind + " must leave the queue job failed without a skip disposition");
            expect(task.status == "failed" &&
                       task.error.find("containment:output_conflict:") !=
                           std::string::npos,
                   kind + " must persist the stable task failure");
            expect(!fs::exists(workspace_root / "_attempts"),
                   kind + " must fail before creating an attempt workspace");
            expect(count_files_with_name_token(library_root, ".publish-task-") == 0,
                   kind + " must not stage a publication temporary");
            expect(!fs::exists(library_root / "clip.ja.srt"),
                   kind + " must not publish a Japanese subtitle");

            struct stat after {};
            expect(::lstat(subtitle.c_str(), &after) == 0,
                   kind + " adjacent entry must remain present");
            expect(before.st_dev == after.st_dev && before.st_ino == after.st_ino &&
                       before.st_mode == after.st_mode,
                   kind + " adjacent entry must not be removed or replaced");
            if (kind == "directory") {
                expect(read_file(subtitle / "marker") == "preserve directory",
                       "directory contents must remain unchanged");
            } else if (kind == "fifo") {
                expect(S_ISFIFO(after.st_mode), "the adjacent FIFO must remain a FIFO");
            } else if (kind == "dangling-symlink") {
                expect(fs::read_symlink(subtitle) == dangling_target,
                       "the dangling symlink must remain unchanged");
                expect(!fs::exists(dangling_target),
                       "the dangling symlink target must not be created");
            } else {
                expect(fs::read_symlink(subtitle) == outside_target,
                       "the external-target symlink must remain unchanged");
                expect(read_file(outside_target) == "outside bytes",
                       "the external regular file must not be followed or modified");
            }
        } catch (const std::exception& error) {
            failures += kind + ": " + error.what() + "\n";
        }
    }

    expect(failures.empty(),
           "strict non-regular subtitle conflicts failed:\n" + failures);
}

void test_strict_descriptor_pin_rejects_a_swap_after_path_validation_before_open() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    fs::create_directories(input_parent);
    fs::create_directories(outside_root);
    write_file(input, "captured input");
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);

    bool rejected = false;
    try {
        (void)vt::open_validated_queue_containment_handle(
            contract,
            canonical_input,
            [&] {
                fs::rename(input_parent, moved_parent);
                fs::create_directory_symlink(moved_parent, input_parent);
            });
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find(
                       "containment:input_outside_library:") != std::string::npos;
    }
    expect(rejected,
           "descriptor pinning must reject a parent symlink installed after validation");
    expect(read_file(moved_parent / "clip.mp4") == "captured input",
           "rejected descriptor pinning must not modify the moved outside input");
}

void test_strict_descriptor_pin_keeps_input_bytes_and_reopens_publication_safely() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    const fs::path redirect_parent = outside_root / "redirect";
    const fs::path staged_source = dir / "staged.srt";
    const std::string staged_name = ".clip.srt.publish-test";
    fs::create_directories(input_parent);
    fs::create_directories(redirect_parent);
    write_file(input, "captured input");
    write_file(redirect_parent / "clip.mp4", "redirected input");
    write_file(staged_source, "staged subtitle");
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);
    vt::QueueContainmentHandle handle =
        vt::open_validated_queue_containment_handle(contract, canonical_input);
    vt::QueuePublicationAnchor staged_anchor = handle.open_publication_anchor();
    staged_anchor.stage_file(staged_source, staged_name);
    expect(read_file(input_parent / staged_name) == "staged subtitle",
           "strict staging should use the pinned publication directory");
    bool publication_rejected = false;
    try {
        (void)vt::open_queue_publication_anchor_for_commit(
            handle,
            contract,
            canonical_input,
            staged_anchor,
            [&] {
                fs::rename(input_parent, moved_parent);
                fs::create_directory_symlink(redirect_parent, input_parent);
            });
    } catch (const std::runtime_error& error) {
        publication_rejected = std::string(error.what()).find(
                                   "containment:input_outside_library:") !=
                               std::string::npos;
    }
    expect(publication_rejected,
           "publication must reopen the current parent below the captured root");
    expect(read_descriptor_bytes(handle.input_fd()) == "captured input",
           "the pinned input descriptor must not follow a later redirect");
    staged_anchor.remove_entry(staged_name);
    expect(!fs::exists(moved_parent / staged_name),
           "aborted staging should clean up through the original directory descriptor");
    expect(!fs::exists(redirect_parent / staged_name),
           "descriptor cleanup must not follow the replacement path");
    expect(!fs::exists(redirect_parent / "clip.srt"),
           "the redirected outside parent must remain unpublished");
}

void test_strict_publication_anchor_uses_dirfd_relative_commit_operations() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path first_source = dir / "first.srt";
    const fs::path second_source = dir / "second.srt";
    fs::create_directories(input_parent);
    write_file(input, "captured input");
    write_file(first_source, "first subtitle");
    write_file(second_source, "second subtitle");
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);
    vt::validate_queue_containment(contract, canonical_input);
    vt::QueueContainmentHandle handle =
        vt::open_queue_containment_handle(contract, canonical_input);
    vt::QueuePublicationAnchor anchor = handle.open_publication_anchor();

    anchor.stage_file(first_source, ".clip.srt.first");
    expect(anchor.install_entry_if_absent(".clip.srt.first", "clip.srt") ==
               vt::QueuePublicationInstallOutcome::Installed,
           "the first no-clobber installation should succeed");
    anchor.remove_entry(".clip.srt.first");
    expect(read_file(input_parent / "clip.srt") == "first subtitle",
           "the anchored no-clobber installation should publish the staged bytes");

    anchor.stage_file(second_source, ".clip.srt.second");
    expect(anchor.install_entry_if_absent(".clip.srt.second", "clip.srt") ==
               vt::QueuePublicationInstallOutcome::ExistingRegularFile,
           "anchored no-clobber installation must preserve an existing subtitle");
    expect(read_file(input_parent / "clip.srt") == "first subtitle",
           "no-clobber publication must not replace the existing subtitle");
    anchor.replace_entry(".clip.srt.second", "clip.srt");
    expect(read_file(input_parent / "clip.srt") == "second subtitle",
           "anchored replacement should atomically install the staged bytes");

    const fs::path conflict = input_parent / "late-conflict.srt";
    fs::create_directory(conflict);
    write_file(conflict / "marker", "preserve late conflict");
    anchor.stage_file(first_source, ".late-conflict.srt.staged");
    bool non_regular_conflict_rejected = false;
    try {
        (void)anchor.install_entry_if_absent(
            ".late-conflict.srt.staged", "late-conflict.srt");
    } catch (const std::runtime_error& error) {
        non_regular_conflict_rejected =
            std::string(error.what()).find("containment:output_conflict:") !=
            std::string::npos;
    }
    expect(non_regular_conflict_rejected,
           "a non-regular entry created before the final no-clobber install "
           "must fail closed");
    expect(read_file(conflict / "marker") == "preserve late conflict",
           "the final no-clobber conflict must preserve the non-regular entry");
    expect(fs::is_regular_file(input_parent / ".late-conflict.srt.staged"),
           "a rejected late conflict must leave its staged file available for cleanup");
    anchor.remove_entry(".late-conflict.srt.staged");
}

void test_strict_worker_feeds_ffmpeg_from_the_pinned_input_descriptor() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    const fs::path redirect_parent = outside_root / "redirect";
    const fs::path workspace_root = dir / "translate-output";
    const fs::path fake_ffmpeg = dir / "swap-ffmpeg";
    const fs::path fake_whisper = dir / "fake-whisper";
    const fs::path fake_curl = dir / "fake-curl";
    const fs::path fake_model = dir / "model.bin";
    const fs::path bytes_read_marker = dir / "ffmpeg-input-bytes";
    fs::create_directories(input_parent);
    fs::create_directories(redirect_parent);
    write_file(input, "captured video bytes");
    write_file(redirect_parent / "clip.mp4", "redirected video bytes");
    write_file(fake_model, "model");
    write_input_swapping_ffmpeg_script(
        fake_ffmpeg,
        input_parent,
        moved_parent,
        redirect_parent,
        bytes_read_marker);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);

    std::vector<std::string> submit_args = {
        "queue-submit",
        "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole",
        "--ffmpeg", fake_ffmpeg.string(),
        "--whisper-cli", fake_whisper.string(),
        "--whisper-model", fake_model.string(),
        "--curl", fake_curl.string(),
        "--translator", "llamacpp",
        "--translator-base-url", "http://127.0.0.1:19999/v1",
    };
    append_containment_args(submit_args, contract);
    submit_args.push_back(canonical_input.string());
    const vt::ProcessResult submit = run_video_translator(submit_args);
    expect(submit.exit_code == 0,
           "pinned-input fixture should enqueue: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator_bounded({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "strict-pinned-input", "--stages", "whole",
        "--once", "--max-attempts", "1",
    }, std::chrono::seconds(8));

    expect(read_file(bytes_read_marker) == "captured video bytes",
           "the production worker must feed ffmpeg from the pinned input descriptor");
    expect(worker.exit_code != 0,
           "the later publication fence should reject the parent redirect");
    expect(!fs::exists(moved_parent / "clip.srt") &&
               !fs::exists(redirect_parent / "clip.srt"),
           "the input swap must not publish beside either outside path");
}

void test_strict_submission_rejects_a_symlink_swap_before_queue_mutation() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    const fs::path workspace_root = dir / "translate-output";
    fs::create_directories(input_parent);
    fs::create_directories(outside_root);
    write_file(input, "video");
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);
    fs::rename(input_parent, moved_parent);
    fs::create_directory_symlink(moved_parent, input_parent);

    const vt::ProcessResult submit =
        submit_strict_fixture_job(workspace_root, canonical_input, contract);

    expect(submit.exit_code != 0,
           "a strict submission must reject an input swapped after capture");
    expect(submit.stderr_text.find("containment:input_outside_library") !=
               std::string::npos,
           "strict submission should report a stable containment category");
    const fs::path queue_path = workspace_root / "_queue" / "queue.sqlite";
    if (fs::exists(queue_path)) {
        vt::QueueDb queue = vt::QueueDb::open(queue_path);
        queue.initialize();
        expect(queue.jobs().empty(), "a stale path must never be queued");
    }
}

void test_strict_worker_rejects_a_parent_symlink_swap_before_pipeline() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "clip.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    const fs::path workspace_root = dir / "translate-output";
    fs::create_directories(input_parent);
    fs::create_directories(outside_root);
    write_file(input, "video");
    const fs::path canonical_input = fs::canonical(input);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);
    const vt::ProcessResult submit =
        submit_strict_fixture_job(workspace_root, canonical_input, contract);
    expect(submit.exit_code == 0, "strict swap fixture should enqueue before mutation");
    fs::rename(input_parent, moved_parent);
    fs::create_directory_symlink(moved_parent, input_parent);

    const vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root", workspace_root.string(),
        "--worker-id", "strict-swap-worker",
        "--stages", "whole",
        "--once",
        "--max-attempts", "1",
    });

    expect(worker.exit_code != 0,
           "worker should fail a strict job whose parent now resolves outside");
    expect(!fs::exists(moved_parent / "clip.srt"),
           "rejected strict worker must not publish outside the permitted root");
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();
    const vt::QueueJob job = queue.jobs().front();
    const vt::QueueTask task = queue.tasks_for_job(job.id).front();
    expect(job.status == "failed", "rejected strict job should fail durably");
    expect(task.error.find("containment:input_outside_library") != std::string::npos,
           "worker failure should retain the stable containment category");
    expect(!fs::exists(workspace_root / "_attempts"),
           "pre-pipeline containment rejection should create no attempt workspace");
}

void test_strict_worker_rejects_root_and_input_inode_replacement() {
    {
        const fs::path dir = make_case_dir();
        const fs::path library_root = dir / "library";
        const fs::path moved_root = dir / "library-original";
        const fs::path input = library_root / "root-swap.mp4";
        const fs::path workspace_root = dir / "translate-output";
        fs::create_directories(library_root);
        write_file(input, "original");
        const vt::QueueContainmentContract contract =
            capture_containment_contract(library_root, input);
        const vt::ProcessResult submit = submit_strict_fixture_job(
            workspace_root, fs::canonical(input), contract);
        expect(submit.exit_code == 0, "root replacement fixture should enqueue");
        fs::rename(library_root, moved_root);
        fs::create_directories(library_root);
        write_file(input, "replacement");

        const vt::ProcessResult worker = run_video_translator({
            "queue-worker", "--workspace-root", workspace_root.string(),
            "--worker-id", "strict-root-replacement", "--stages", "whole",
            "--once", "--max-attempts", "1",
        });
        expect(worker.exit_code != 0, "root inode replacement must reject the job");
        expect(!fs::exists(library_root / "root-swap.srt") &&
                   !fs::exists(moved_root / "root-swap.srt"),
               "root replacement rejection must not publish to either tree");
        vt::QueueDb queue =
            vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
        queue.initialize();
        expect(queue.tasks_for_job(queue.jobs().front().id).front().error.find(
                   "containment:library_root_changed") != std::string::npos,
               "root identity failure should use a stable category");
    }

    {
        const fs::path dir = make_case_dir();
        const fs::path library_root = dir / "library";
        const fs::path input = library_root / "input-swap.mp4";
        const fs::path workspace_root = dir / "translate-output";
        fs::create_directories(library_root);
        write_file(input, "original");
        const vt::QueueContainmentContract contract =
            capture_containment_contract(library_root, input);
        const vt::ProcessResult submit = submit_strict_fixture_job(
            workspace_root, fs::canonical(input), contract);
        expect(submit.exit_code == 0, "input replacement fixture should enqueue");
        fs::rename(input, library_root / "input-swap.old");
        write_file(input, "replacement");

        const vt::ProcessResult worker = run_video_translator({
            "queue-worker", "--workspace-root", workspace_root.string(),
            "--worker-id", "strict-input-replacement", "--stages", "whole",
            "--once", "--max-attempts", "1",
        });
        expect(worker.exit_code != 0, "input inode replacement must reject the job");
        expect(!fs::exists(library_root / "input-swap.srt"),
               "input replacement rejection must not publish an SRT");
        vt::QueueDb queue =
            vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
        queue.initialize();
        expect(queue.tasks_for_job(queue.jobs().front().id).front().error.find(
                   "containment:input_changed") != std::string::npos,
               "input identity failure should use a stable category");
    }
}

void test_strict_worker_revalidates_during_publication_after_pipeline_swap() {
    const fs::path dir = make_case_dir();
    const fs::path library_root = dir / "library";
    const fs::path input_parent = library_root / "nested";
    const fs::path input = input_parent / "during-pipeline.mp4";
    const fs::path outside_root = dir / "outside";
    const fs::path moved_parent = outside_root / "moved";
    const fs::path workspace_root = dir / "translate-output";
    const fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    const fs::path fake_whisper = dir / "fake-whisper";
    const fs::path fake_curl = dir / "swap-curl";
    const fs::path fake_model = dir / "model.bin";
    const fs::path swapped_marker = dir / "swapped";
    fs::create_directories(input_parent);
    fs::create_directories(outside_root);
    write_file(input, "video");
    write_file(fake_model, "model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_parent_swap_curl_script(
        fake_curl, input_parent, moved_parent, swapped_marker);
    const fs::path canonical_input = fs::canonical(input);
    const vt::PathPlan canonical_plan =
        vt::create_path_plan(canonical_input, workspace_root);
    const vt::QueueContainmentContract contract =
        capture_containment_contract(library_root, input);

    std::vector<std::string> submit_args = {
        "queue-submit",
        "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole",
        "--ffmpeg", fake_ffmpeg.string(),
        "--whisper-cli", fake_whisper.string(),
        "--whisper-model", fake_model.string(),
        "--curl", fake_curl.string(),
        "--translator", "llamacpp",
        "--translator-base-url", "http://127.0.0.1:19999/v1",
    };
    append_containment_args(submit_args, contract);
    submit_args.push_back(canonical_input.string());
    const vt::ProcessResult submit = run_video_translator(submit_args);
    expect(submit.exit_code == 0, "pipeline-swap fixture should enqueue");

    const vt::ProcessResult worker = run_video_translator_bounded({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "strict-publication-swap", "--stages", "whole",
        "--once", "--max-attempts", "1",
    }, std::chrono::seconds(8));

    expect(fs::exists(swapped_marker), "fixture must swap the parent during translation");
    expect(worker.exit_code != 0,
           "strict publication should fail after the pipeline-time swap");
    expect(!fs::exists(moved_parent / "during-pipeline.srt"),
           "publication fence must not write an SRT outside the root");
    expect(!fs::exists(canonical_plan.job_db_path),
           "publication fence must not publish checkpoint state after containment loss");
    expect(count_files_with_name_token(outside_root, ".publish-task-") == 0,
           "containment must be checked before adjacent publication staging");
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();
    const vt::QueueTask task =
        queue.tasks_for_job(queue.jobs().front().id).front();
    expect(task.error.find("containment:input_outside_library") != std::string::npos,
           "publication-time failure should retain the containment category");
}

void test_queue_status_json_escapes_control_bytes_in_task_errors() {
    fs::path dir = make_case_dir();
    fs::path workspace_root = dir / "translate-output";
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = (dir / "failed.mp4").string();
    spec.workspace_root = workspace_root.string();
    spec.mode = "whole";
    const vt::QueueJob job = queue.enqueue_job(spec);
    const vt::QueueTask task = *queue.lease_next_task("error-worker", {"whole"}, 30000);
    expect(queue.fail_task(
               task.id,
               "error-worker",
               task.lease_generation,
               std::string("stderr: \x1b[31mred\b"),
               1,
               0),
           "error fixture worker should fail its owned task");

    vt::ProcessResult status = run_video_translator({
        "queue-status",
        "--json",
        "--workspace-root",
        workspace_root.string(),
    });
    expect(status.exit_code == 0, "JSON queue status should succeed: " + status.stderr_text);
    expect(status.stdout_text.find("\\u001b") != std::string::npos,
           "JSON should escape an ANSI escape byte");
    expect(status.stdout_text.find("\\u0008") != std::string::npos,
           "JSON should escape a backspace byte");
    expect(is_valid_json(status.stdout_text), "queue status should remain valid parsed JSON");
    expect(queue.job(job.id)->status == "failed", "fixture job should retain its failed state");
}

void test_queue_status_json_paginates_beneath_a_stable_high_watermark() {
    const fs::path dir = make_case_dir();
    const fs::path workspace_root = dir / "translate-output";
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();

    vt::QueueJobSpec spec;
    spec.workspace_root = workspace_root.string();
    spec.mode = "whole";
    spec.options_json = "{}";
    for (const std::string& name : {"page-one.mp4", "page-two.mp4", "page-three.mp4"}) {
        spec.input_path = (dir / name).string();
        (void)queue.enqueue_job(spec);
    }

    const vt::ProcessResult first = run_video_translator({
        "queue-status", "--json", "--page-size", "2",
        "--workspace-root", workspace_root.string(),
    });
    expect(first.exit_code == 0,
           "first queue status page should succeed: " + first.stderr_text);
    expect(is_valid_json(first.stdout_text),
           "first queue status page should be parsed JSON");
    expect(first.stdout_text.find("page-one.mp4") != std::string::npos &&
               first.stdout_text.find("page-two.mp4") != std::string::npos &&
               first.stdout_text.find("page-three.mp4") == std::string::npos,
           "first queue page should contain exactly its first two jobs");
    const std::string cursor = required_json_string_field(first.stdout_text, "nextCursor");

    spec.input_path = (dir / "after-high-watermark.mp4").string();
    (void)queue.enqueue_job(spec);

    const vt::ProcessResult second = run_video_translator({
        "queue-status", "--json", "--page-size", "2", "--cursor", cursor,
        "--workspace-root", workspace_root.string(),
    });
    expect(second.exit_code == 0,
           "second queue status page should succeed: " + second.stderr_text);
    expect(is_valid_json(second.stdout_text),
           "second queue status page should be parsed JSON");
    expect(second.stdout_text.find("page-three.mp4") != std::string::npos,
           "second queue page should contain the remaining snapshotted job");
    expect(second.stdout_text.find("page-one.mp4") == std::string::npos &&
               second.stdout_text.find("page-two.mp4") == std::string::npos,
           "keyset continuation should not repeat earlier jobs");
    expect(second.stdout_text.find("after-high-watermark.mp4") == std::string::npos,
           "continuation should exclude jobs created after the first-page watermark");
    expect(second.stdout_text.find("\"nextCursor\":null") != std::string::npos,
           "the final queue page should terminate pagination explicitly");

    const vt::ProcessResult human = run_video_translator({
        "queue-status", "--workspace-root", workspace_root.string(),
    });
    expect(human.exit_code == 0, "human queue status should remain available");
    expect(human.stdout_text.find("page-one.mp4") != std::string::npos &&
               human.stdout_text.find("page-two.mp4") != std::string::npos &&
               human.stdout_text.find("page-three.mp4") != std::string::npos &&
               human.stdout_text.find("after-high-watermark.mp4") != std::string::npos,
           "human queue status should remain full-history and unpaginated");
}

void test_queue_worker_restores_submitted_runtime_options() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "queued-real.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        "--translator",
        "llamacpp",
        "--translator-model",
        "queued-model",
        "--translator-base-url",
        "http://127.0.0.1:19999/v1",
        input.string(),
    });
    expect(submit.exit_code == 0, "queue submit should succeed: " + submit.stderr_text);

    vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "restore-worker",
        "--stages",
        "whole",
        "--once",
    });
    expect(worker.exit_code == 0, "queue worker should use submitted runtime options: " +
                                      worker.stderr_text);

    expect(fs::exists(dir / "queued-real.srt"), "queued real worker should export SRT");
    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    const vt::PathPlan plan = vt::prepare_pipeline_workspace(options);
    const std::string translated =
        read_file(plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl");
    expect(translated.find("\"translator_backend\":\"llamacpp:queued-model\"") !=
               std::string::npos,
           "queued worker should restore submitted translator provider and model");
}

void test_managed_queue_worker_uses_runtime_endpoint_and_reports_policy() {
    const fs::path dir = make_case_dir();
    const fs::path input = dir / "managed.mp4";
    const fs::path workspace_root = dir / "translate-output";
    const fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    const fs::path fake_whisper = dir / "fake-whisper";
    const fs::path fake_curl = dir / "fake-curl";
    const fs::path fake_model = dir / "model.bin";
    const fs::path curl_log = dir / "curl-args.txt";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_recording_curl_script(fake_curl, curl_log);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit", "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole", "--ffmpeg", fake_ffmpeg.string(),
        "--whisper-cli", fake_whisper.string(), "--whisper-model", fake_model.string(),
        "--curl", fake_curl.string(), "--translator", "llamacpp",
        "--translator-model", "qwen3.8-27b-local", "--translator-base-url",
        "http://127.0.0.1:18080/v1", "--translator-endpoint-policy", "managed",
        input.string(),
    });
    expect(submit.exit_code == 0,
           "managed queue submit should succeed: " + submit.stderr_text);

    const vt::ProcessResult status = run_video_translator({
        "queue-status", "--json", "--workspace-root", workspace_root.string(),
    });
    expect(status.stdout_text.find("\"translatorEndpointPolicy\":\"managed\"") !=
               std::string::npos,
           "managed endpoint policy should round-trip through queue status");

    const vt::ProcessResult worker = run_video_translator({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "managed-worker", "--stages", "whole", "--once",
        "--managed-translator-base-url", "http://127.0.0.1:18081/v1",
        "--managed-translator-model", "qwen3.8-27b-local",
    });
    expect(worker.exit_code == 0,
           "managed queue worker should succeed: " + worker.stderr_text);
    const std::string curl_arguments = read_file(curl_log);
    expect(curl_arguments.find("http://127.0.0.1:18081/v1") != std::string::npos,
           "managed queue job must use the runtime-selected endpoint");
    expect(curl_arguments.find("http://127.0.0.1:18080/v1") == std::string::npos,
           "managed queue job must not use its stale saved endpoint");
}

void test_pinned_queue_worker_ignores_managed_runtime_endpoint() {
    const fs::path dir = make_case_dir();
    const fs::path input = dir / "pinned.mp4";
    const fs::path workspace_root = dir / "translate-output";
    const fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    const fs::path fake_whisper = dir / "fake-whisper";
    const fs::path fake_curl = dir / "fake-curl";
    const fs::path fake_model = dir / "model.bin";
    const fs::path curl_log = dir / "curl-args.txt";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_recording_curl_script(fake_curl, curl_log);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit", "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole", "--ffmpeg", fake_ffmpeg.string(),
        "--whisper-cli", fake_whisper.string(), "--whisper-model", fake_model.string(),
        "--curl", fake_curl.string(), "--translator", "llamacpp",
        "--translator-model", "qwen3.8-27b-local", "--translator-base-url",
        "http://127.0.0.1:18080/v1", "--translator-endpoint-policy", "pinned",
        input.string(),
    });
    expect(submit.exit_code == 0,
           "pinned queue submit should succeed: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "pinned-worker", "--stages", "whole", "--once",
        "--managed-translator-base-url", "http://127.0.0.1:18081/v1",
        "--managed-translator-model", "qwen3.8-27b-local",
    });
    expect(worker.exit_code == 0,
           "pinned queue worker should succeed: " + worker.stderr_text);
    const std::string curl_arguments = read_file(curl_log);
    expect(curl_arguments.find("http://127.0.0.1:18080/v1") != std::string::npos,
           "pinned queue job must retain its submitted endpoint");
    expect(curl_arguments.find("http://127.0.0.1:18081/v1") == std::string::npos,
           "pinned queue job must ignore the managed runtime endpoint");
}

void test_legacy_endpoint_policy_inference_is_narrow() {
    const fs::path dir = make_case_dir();

    const auto status_for = [&](const std::string& case_name,
                                const std::string& mode,
                                const std::string& base_url,
                                bool strict) {
        const fs::path case_dir = dir / case_name;
        const fs::path library_root = case_dir / "library";
        const fs::path input = library_root / (case_name + ".mp4");
        const fs::path workspace_root = case_dir / "translate-output";
        fs::create_directories(library_root);
        write_file(input, "fake mp4 bytes");

        std::vector<std::string> submit_args{
            "queue-submit", "--fixture", "--workspace-root", workspace_root.string(),
            "--queue-mode", mode, "--translator", "llamacpp",
            "--translator-model", "qwen3.8-27b-local", "--translator-base-url", base_url,
            "--translator-endpoint-policy", "managed",
        };
        if (strict) {
            append_containment_args(
                submit_args, capture_containment_contract(library_root, input));
        }
        submit_args.push_back(fs::canonical(input).string());
        const vt::ProcessResult submit = run_video_translator(submit_args);
        expect(submit.exit_code == 0,
               "legacy policy fixture should submit: " + submit.stderr_text);
        remove_translator_endpoint_policy(
            workspace_root / "_queue" / "queue.sqlite");

        return run_video_translator({
            "queue-status", "--json", "--workspace-root", workspace_root.string(),
        });
    };

    const vt::ProcessResult managed = status_for(
        "strict-loopback", "whole", "http://127.0.0.1:18080/v1", true);
    expect(managed.stdout_text.find("\"translatorEndpointPolicy\":\"managed\"") !=
               std::string::npos,
           "policy-less strict whole loopback jobs in the managed range should infer managed");

    const vt::ProcessResult remote = status_for(
        "strict-remote", "whole", "https://translator.example/v1", true);
    expect(remote.stdout_text.find("\"translatorEndpointPolicy\":\"pinned\"") !=
               std::string::npos,
           "policy-less remote jobs should remain pinned");

    const vt::ProcessResult non_strict = status_for(
        "non-strict-loopback", "whole", "http://127.0.0.1:18080/v1", false);
    expect(non_strict.stdout_text.find("\"translatorEndpointPolicy\":\"pinned\"") !=
               std::string::npos,
           "policy-less non-strict jobs should remain pinned");

    const vt::ProcessResult stage = status_for(
        "stage-loopback", "stage", "http://127.0.0.1:18080/v1", false);
    expect(stage.stdout_text.find("\"jobs\":[]") != std::string::npos,
           "machine status should continue excluding stage-mode jobs");
    const fs::path stage_workspace = dir / "stage-loopback" / "translate-output";
    const vt::ProcessResult stage_human = run_video_translator({
        "queue-status", "--workspace-root", stage_workspace.string(),
    });
    expect(stage_human.stdout_text.find("\tpinned\t") != std::string::npos,
           "policy-less stage jobs should remain pinned in human status");
}

void test_managed_queue_worker_uses_runtime_route_model() {
    const fs::path dir = make_case_dir();
    const fs::path input = dir / "routed.mp4";
    const fs::path workspace_root = dir / "translate-output";
    const fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    const fs::path fake_whisper = dir / "fake-whisper";
    const fs::path fake_curl = dir / "fake-curl";
    const fs::path fake_model = dir / "model.bin";
    const fs::path curl_log = dir / "curl-log.txt";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    {
        std::ofstream out(fake_curl, std::ios::binary);
        out << "#!/bin/sh\n"
            << "for arg in \"$@\"; do\n"
            << "  printf '%s\\n' \"$arg\" >> '" << curl_log.string() << "'\n"
            << "  case \"$arg\" in @*) cat \"${arg#@}\" >> '" << curl_log.string()
            << "' ;; esac\n"
            << "done\n"
            << "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'\n";
    }
    fs::permissions(fake_curl, fs::perms::owner_exec | fs::perms::owner_read |
                                   fs::perms::owner_write);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit", "--workspace-root", workspace_root.string(),
        "--queue-mode", "whole", "--ffmpeg", fake_ffmpeg.string(),
        "--whisper-cli", fake_whisper.string(), "--whisper-model", fake_model.string(),
        "--curl", fake_curl.string(), "--translator", "llamacpp",
        "--translator-model", "queued-model",
        "--translator-base-url", "http://127.0.0.1:18080/v1",
        "--translator-endpoint-policy", "managed", input.string(),
    });
    expect(submit.exit_code == 0,
           "routed queue submit should succeed: " + submit.stderr_text);

    const vt::ProcessResult worker = run_video_translator({
        "queue-worker", "--workspace-root", workspace_root.string(),
        "--worker-id", "routed-worker", "--stages", "whole", "--once",
        "--managed-translator-base-url", "http://spark.test:30000/v1",
        "--managed-translator-model", "runtime-model",
    });
    expect(worker.exit_code == 0,
           "managed queue worker should accept the routed model: " + worker.stderr_text);
    const std::string curl_log_text = read_file(curl_log);
    expect(curl_log_text.find("http://spark.test:30000/v1/chat/completions") !=
               std::string::npos,
           "managed queue job must call the runtime-selected route");
    expect(curl_log_text.find("\"model\":\"runtime-model\"") != std::string::npos,
           "managed queue job must request the runtime-selected route model");
    expect(curl_log_text.find("queued-model") == std::string::npos,
           "managed queue job must not request its queued model from another route");
}

void test_whole_worker_renews_lease_during_pipeline() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "slow-queued.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "slow-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path translation_started = dir / "translation-started";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_slow_curl_script(fake_curl, translation_started);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0, "slow queue submit should succeed: " + submit.stderr_text);

    auto worker = std::async(std::launch::async, [&] {
        return run_video_translator_bounded({
            "queue-worker",
            "--workspace-root",
            workspace_root.string(),
            "--worker-id",
            "slow-owner",
            "--stages",
            "whole",
            "--once",
            "--lease-ms",
            "90",
        }, std::chrono::seconds(5));
    });

    wait_for_file(translation_started, "slow worker should enter the translation stage");
    std::this_thread::sleep_for(std::chrono::milliseconds(180));
    vt::QueueDb competitor =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    competitor.initialize();
    const std::optional<vt::QueueTask> reclaimed =
        competitor.lease_next_task("competitor", {"whole"}, 300000);
    const vt::ProcessResult worker_result = worker.get();

    expect(!reclaimed.has_value(),
           "competitor must not reclaim a task whose pipeline exceeded its original lease");
    expect(worker_result.exit_code == 0,
           "slow whole worker should complete: " + worker_result.stderr_text);
    expect(competitor.jobs().front().status == "succeeded",
           "renewing worker should finish the job");
}

void test_whole_worker_spawns_repeatedly_while_lease_renewal_thread_is_active() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "spawn-stress.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "many-segments-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_many_segments_whisper_script(fake_whisper, 24);
    write_success_curl_script(fake_curl);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "spawn-stress queue submit should succeed: " + submit.stderr_text);

    vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "spawn-stress-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "60",
    });
    expect(worker.exit_code == 0,
           "worker should safely spawn while its renewal thread runs: " +
               worker.stderr_text);
    expect(read_file(dir / "spawn-stress.srt").find("\n24\n") != std::string::npos,
           "spawn stress should translate and export every segment");
}

void test_bulk_publication_does_not_hold_queue_writer_lock() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "bulk-publication.mp4";
    fs::path workspace_root = dir / "translate-output";
    write_file(input, "fake mp4 bytes");
    const vt::PathPlan plan = vt::create_path_plan(input, workspace_root);
    write_many_workspace_files(plan.workspace_dir / "requests", 5000);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--fixture",
        input.string(),
    });
    expect(submit.exit_code == 0,
           "bulk-publication submit should succeed: " + submit.stderr_text);

    vt::QueueDb observer =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    observer.initialize();
    vt::CommandSpec worker;
    worker.executable = VIDEO_TRANSLATOR_BINARY;
    worker.args = {
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "bulk-publication-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "90",
    };

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(15);
    auto next_probe = std::chrono::steady_clock::now();
    std::chrono::milliseconds maximum_writer_latency{0};
    const vt::ProcessResult result = vt::run_process(worker, [&] {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_probe) {
            const auto write_started = std::chrono::steady_clock::now();
            observer.record_worker_heartbeat(
                "bulk-publication-observer", {"whole"});
            const auto write_finished = std::chrono::steady_clock::now();
            maximum_writer_latency = std::max(
                maximum_writer_latency,
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    write_finished - write_started));
            next_probe = write_finished + std::chrono::milliseconds(5);
        }
        return std::chrono::steady_clock::now() >= deadline;
    });

    expect(result.exit_code == 0,
           "bulk-publication worker should retain its lease and finish: " +
               result.stderr_text);
    expect(maximum_writer_latency < std::chrono::milliseconds(250),
           "bulk file staging must not hold the QueueDb writer lock; max latency was " +
               std::to_string(maximum_writer_latency.count()) + " ms");
}

void test_no_resume_lost_attempt_cannot_mutate_canonical_audio() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "no-resume-lost-audio.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "blocking-replacement-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path extraction_written = dir / "extraction-written";
    const std::string canonical_audio_body = "canonical audio bytes";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    const vt::PathPlan canonical_plan =
        vt::create_path_plan(input, workspace_root);
    const fs::path canonical_audio =
        canonical_plan.workspace_dir / "audio.wav";
    fs::create_directories(canonical_plan.workspace_dir);
    write_file(canonical_audio, canonical_audio_body);
    {
        vt::JobDb db = vt::JobDb::open(canonical_plan.job_db_path);
        db.initialize();
        db.upsert_job(input.string(), canonical_plan.content_hash);
        db.set_stage_status("audio", vt::StageStatus::Succeeded);
        db.record_artifact(
            "audio.wav",
            canonical_audio.string(),
            vt::file_content_hash(canonical_audio));
    }
    write_blocking_replacement_ffmpeg_script(
        fake_ffmpeg, extraction_written);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--no-resume",
        "--keep-workspace-audio",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "no-resume ownership-loss submit should succeed: " +
               submit.stderr_text);

    std::int64_t task_id = 0;
    std::int64_t next_generation = 0;
    {
        vt::QueueDb queue =
            vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
        queue.initialize();
        const vt::QueueTask task =
            queue.tasks_for_job(queue.jobs().front().id).front();
        task_id = task.id;
        next_generation = task.lease_generation + 1;
    }
    const fs::path attempt_root =
        workspace_root / "_attempts" /
        ("task-" + std::to_string(task_id) + "-lease-" +
         std::to_string(next_generation));
    const vt::PathPlan attempt_plan =
        vt::create_path_plan(input, attempt_root);
    const fs::path attempt_audio = attempt_plan.workspace_dir / "audio.wav";

    vt::CommandSpec worker;
    worker.executable = VIDEO_TRANSLATOR_BINARY;
    worker.args = {
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "no-resume-losing-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "90",
    };
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool extraction_observed = false;
    bool ownership_replaced = false;
    bool same_inode_during_extraction = false;
    std::error_code equivalence_error;
    std::string canonical_bytes_during_extraction;
    const vt::ProcessResult worker_result = vt::run_process(worker, [&] {
        if (!extraction_observed && fs::exists(extraction_written)) {
            same_inode_during_extraction = fs::equivalent(
                canonical_audio, attempt_audio, equivalence_error);
            canonical_bytes_during_extraction = read_file(canonical_audio);
            extraction_observed = true;
            replace_task_owner(
                workspace_root / "_queue" / "queue.sqlite",
                "no-resume-replacement-worker");
            ownership_replaced = true;
        }
        return std::chrono::steady_clock::now() >= deadline;
    });

    expect(extraction_observed,
           "no-resume fixture should observe the rewritten attempt audio");
    expect(!equivalence_error,
           "canonical and attempt audio inode comparison should succeed");
    expect(!same_inode_during_extraction,
           "no-resume extraction must write a private attempt audio inode");
    expect(canonical_bytes_during_extraction == canonical_audio_body,
           "attempt extraction must not mutate canonical audio before its fence");
    expect(ownership_replaced,
           "no-resume fixture should replace ownership after extraction writes");
    expect(worker_result.exit_code == 2,
           "ownership-lost no-resume worker should exit without publication");
    expect(read_file(canonical_audio) == canonical_audio_body,
           "ownership loss must leave canonical audio bytes unchanged");
    expect(!fs::exists(attempt_root),
           "ownership-lost no-resume attempt should remove its private root");
}

void test_whole_worker_cancels_pipeline_after_losing_lease() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "lost-lease.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "cancellable-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path translation_started = dir / "translation-started";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_cancellable_curl_script(fake_curl, translation_started);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "ownership-loss queue submit should succeed: " + submit.stderr_text);

    vt::CommandSpec worker;
    worker.executable = VIDEO_TRANSLATOR_BINARY;
    worker.args = {
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "losing-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "90",
    };
    const fs::path queue_database =
        workspace_root / "_queue" / "queue.sqlite";
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool ownership_replaced = false;
    const vt::ProcessResult worker_result = vt::run_process(worker, [&] {
        if (!ownership_replaced && fs::exists(translation_started)) {
            replace_task_owner(queue_database, "replacement-worker");
            ownership_replaced = true;
        }
        return std::chrono::steady_clock::now() >= deadline;
    });

    expect(ownership_replaced,
           "ownership-loss fixture should replace the running worker");
    expect(worker_result.exit_code == 2,
           "one-shot worker should report lost lease without a terminal queue mutation");
    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();
    const vt::QueueTask task = queue.tasks_for_job(queue.jobs().front().id).front();
    expect(task.status == "running", "lost worker should not change task status");
    expect(task.worker_id == "replacement-worker",
           "lost worker should preserve replacement ownership");
    expect(!fs::exists(dir / "lost-lease.srt"),
           "cancelled stale worker must not export subtitles");
    expect(!fs::exists(workspace_root / "_attempts" /
                       ("task-" + std::to_string(task.id) + "-lease-" +
                        std::to_string(task.lease_generation))),
           "a lost worker should remove its private attempt root");
    expect(count_files_with_name_token(dir, ".publish-task-") == 0,
           "an ownership-lost worker should remove every staged publication file");
}

void test_worker_forwards_outer_cancellation_to_nested_process_group() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "nested-cancellation.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "term-ignoring-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path curl_pid = dir / "curl.pid";
    fs::path curl_started = dir / "curl-started";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_term_ignoring_curl_script(fake_curl, curl_pid, curl_started);

    const vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "nested-cancellation queue submit should succeed: " +
               submit.stderr_text);

    vt::CommandSpec worker;
    worker.executable = VIDEO_TRANSLATOR_BINARY;
    worker.args = {
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "nested-cancellation-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "300000",
    };
    const auto started = std::chrono::steady_clock::now();
    std::atomic<bool> watchdog_killed{false};
    std::thread watchdog([&] {
        pid_t pid = -1;
        while (std::chrono::steady_clock::now() - started <
               std::chrono::seconds(1)) {
            pid = read_pid_file(curl_pid);
            if (pid > 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (pid <= 0) {
            return;
        }
        while (std::chrono::steady_clock::now() - started <
               std::chrono::milliseconds(2500)) {
            if (::kill(pid, 0) != 0) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (::kill(-pid, SIGKILL) == 0 || ::kill(pid, SIGKILL) == 0) {
            watchdog_killed.store(true);
        }
    });

    bool cancelled = false;
    try {
        (void)vt::run_process(worker, [&] {
            return fs::exists(curl_started) &&
                   std::chrono::steady_clock::now() - started >=
                       std::chrono::milliseconds(100);
        });
    } catch (const std::runtime_error& error) {
        cancelled = std::string(error.what()) == "process cancelled";
    }
    watchdog.join();

    expect(cancelled, "outer worker process should report bounded cancellation");
    expect(!watchdog_killed.load(),
           "worker should forward termination and reap its nested curl process group");
    expect(std::chrono::steady_clock::now() - started <
               std::chrono::milliseconds(2000),
           "nested process-group cancellation should remain bounded");
}

void test_whole_worker_preserves_subtitle_created_during_pipeline() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "late-subtitle.mp4";
    fs::path subtitle = dir / "late-subtitle.srt";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "late-subtitle-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_late_subtitle_curl_script(fake_curl, subtitle);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "late-subtitle queue submit should succeed: " + submit.stderr_text);

    vt::ProcessResult worker = run_video_translator({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "late-subtitle-worker",
        "--stages",
        "whole",
        "--once",
    });
    expect(worker.exit_code == 0,
           "late subtitle should be treated as a successful skip: " + worker.stderr_text);
    expect(read_file(subtitle) == "late user subtitle\n",
           "worker must preserve an SRT created after its initial existence check");

    vt::QueueDb queue =
        vt::QueueDb::open(workspace_root / "_queue" / "queue.sqlite");
    queue.initialize();
    const vt::QueueJob job = queue.jobs().front();
    const vt::QueueTask task = queue.tasks_for_job(job.id).front();
    expect(job.status == "succeeded",
           "late subtitle conflict should leave the queue job succeeded");
    expect(job.disposition == "subtitle_exists",
           "late subtitle conflict should record the skip disposition");
    expect(task.status == "succeeded",
           "late subtitle conflict should complete the task with a skip disposition");

    const vt::PathPlan plan = vt::create_path_plan(input, workspace_root);
    expect(fs::is_regular_file(
               plan.workspace_dir / "artifacts" / "asr.ja.jsonl"),
           "late conflict should preserve the ASR checkpoint");
    expect(fs::is_regular_file(
               plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl"),
           "late conflict should preserve the translation checkpoint");
    vt::JobDb checkpoint_db = vt::JobDb::open(plan.job_db_path);
    checkpoint_db.initialize();
    expect(checkpoint_db.stage_status("asr") == vt::StageStatus::Succeeded,
           "late conflict should retain successful ASR state");
    expect(checkpoint_db.stage_status("translate") == vt::StageStatus::Succeeded,
           "late conflict should retain successful translation state");
    expect(checkpoint_db.stage_status("export") == vt::StageStatus::Partial,
           "late conflict should record export as intentionally incomplete");
}

void test_reclaimed_worker_cannot_overwrite_replacement_checkpoints() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "reclaimed-checkpoints.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "reclaim-race-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path curl_counter = dir / "curl-count";
    fs::path stale_started = dir / "stale-translation-started";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_reclaim_race_curl_script(fake_curl, curl_counter, stale_started);

    vt::ProcessResult submit = run_video_translator({
        "queue-submit",
        "--workspace-root",
        workspace_root.string(),
        "--queue-mode",
        "whole",
        "--ffmpeg",
        fake_ffmpeg.string(),
        "--whisper-cli",
        fake_whisper.string(),
        "--whisper-model",
        fake_model.string(),
        "--curl",
        fake_curl.string(),
        input.string(),
    });
    expect(submit.exit_code == 0,
           "reclaim-race queue submit should succeed: " + submit.stderr_text);

    auto stale_worker = std::async(std::launch::async, [&] {
        return run_video_translator_bounded({
            "queue-worker",
            "--workspace-root",
            workspace_root.string(),
            "--worker-id",
            "stale-checkpoint-worker",
            "--stages",
            "whole",
            "--once",
            "--lease-ms",
            "90",
        }, std::chrono::seconds(5));
    });
    wait_for_file(stale_started,
                  "stale worker should enter its blocked translation request");
    requeue_running_task(workspace_root / "_queue" / "queue.sqlite");

    const vt::ProcessResult replacement = run_video_translator_bounded({
        "queue-worker",
        "--workspace-root",
        workspace_root.string(),
        "--worker-id",
        "replacement-checkpoint-worker",
        "--stages",
        "whole",
        "--once",
        "--lease-ms",
        "300000",
    }, std::chrono::seconds(5));
    const vt::ProcessResult stale = stale_worker.get();
    expect(replacement.exit_code == 0,
           "replacement worker should complete: " + replacement.stderr_text);
    expect(stale.exit_code == 2,
           "reclaimed stale worker should report lost ownership");

    const vt::PathPlan plan = vt::create_path_plan(input, workspace_root);
    const fs::path asr_jsonl = plan.workspace_dir / "artifacts" / "asr.ja.jsonl";
    const fs::path translated_jsonl =
        plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl";
    expect(fs::is_regular_file(asr_jsonl),
           "replacement should retain the safe ASR checkpoint");
    expect(read_file(translated_jsonl).find(u8"替換完成") != std::string::npos,
           "replacement translation artifact should remain authoritative");
    expect(read_file(plan.zh_srt_path).find(u8"替換完成") != std::string::npos,
           "replacement SRT should remain authoritative");

    vt::JobDb checkpoint_db = vt::JobDb::open(plan.job_db_path);
    checkpoint_db.initialize();
    expect(checkpoint_db.stage_status("translate") == vt::StageStatus::Succeeded,
           "stale cancellation must not overwrite replacement checkpoint status");
    std::string last_translate_stage_status;
    std::string last_translation_metric_status;
    for (const vt::PerformanceEvent& event : checkpoint_db.performance_events()) {
        if (event.kind == "stage" && event.name == "translate") {
            last_translate_stage_status = event.status;
        }
        if (event.kind == "llm_segment" && event.name == "chat_completion") {
            last_translation_metric_status = event.status;
        }
    }
    expect(last_translate_stage_status == "succeeded",
           "stale attempt must not append a failed stage event after replacement success");
    expect(last_translation_metric_status == "succeeded",
           "stale attempt must not append a failed metric after replacement success");
}

void test_real_pipeline_cleans_completed_audio_and_resumes_without_rerunning_audio() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "cleanup-resume.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    fs::path ffmpeg_counter = dir / "ffmpeg-count.txt";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_counting_ffmpeg_script(fake_ffmpeg, ffmpeg_counter);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");

    vt::RunResult first = vt::run_pipeline(options);

    expect(!fs::exists(first.plan.workspace_dir / "audio.wav"),
           "completed real pipeline should remove the reusable audio artifact by default");
    expect(read_file(ffmpeg_counter) == "1", "first run should extract audio once");

    vt::RunResult second = vt::run_pipeline(options);

    expect(!fs::exists(second.plan.workspace_dir / "audio.wav"),
           "resume should keep the completed workspace free of audio.wav");
    expect(read_file(ffmpeg_counter) == "1",
           "resume should not rerun ffmpeg when ASR, translation, and export are complete");
    expect(read_file(second.plan.zh_srt_path).find(u8"你好") != std::string::npos,
           "resume without audio should preserve the completed subtitle output");

    fs::remove(second.plan.zh_srt_path);
    vt::RunResult repaired = vt::run_pipeline(options);

    expect(fs::exists(repaired.plan.zh_srt_path),
           "resume should recreate a missing exported SRT from translated JSONL");
    expect(read_file(ffmpeg_counter) == "1",
           "export repair should not rerun ffmpeg when ASR and translation are complete");
}

void test_real_pipeline_can_keep_completed_audio_for_debugging() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "keep-audio.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.cleanup_completed_audio = false;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");

    vt::RunResult result = vt::run_pipeline(options);

    expect(fs::exists(result.plan.workspace_dir / "audio.wav"),
           "keep-workspace-audio should preserve the extracted audio artifact");
}

void test_real_pipeline_wires_external_adapters() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "real.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");

    vt::RunResult result = vt::run_pipeline(options);

    expect(fs::exists(dir / "real.srt"), "real pipeline should write zh-TW SRT");
    expect(!fs::exists(dir / "real.ja.srt"),
           "real pipeline should not write Japanese SRT by default");
    expect(!fs::exists(result.plan.workspace_dir / "audio.wav"),
           "audio artifact should be cleaned after a completed real run");
    expect(fs::exists(result.plan.workspace_dir / "artifacts" / "asr.ja.jsonl"),
           "ASR JSONL should exist");
    expect(read_file(dir / "real.srt").find(u8"你好") != std::string::npos,
           "real pipeline should use translated text");

    vt::JobDb db = vt::JobDb::open(result.plan.job_db_path);
    expect(db.stage_status("audio") == vt::StageStatus::Succeeded, "audio stage should succeed");
    expect(db.stage_status("asr") == vt::StageStatus::Succeeded, "ASR stage should succeed");
    expect(db.stage_status("translate") == vt::StageStatus::Succeeded,
           "translate stage should succeed");
    expect(db.stage_status("export") == vt::StageStatus::Succeeded, "export stage should succeed");
    const std::vector<vt::PerformanceEvent> events = db.performance_events();
    expect(has_event(events, "stage", "audio"), "audio stage event should be recorded");
    expect(has_event(events, "stage", "asr"), "ASR stage event should be recorded");
    expect(has_event(events, "stage", "translate"), "translate stage event should be recorded");
    expect(has_event(events, "stage", "export"), "export stage event should be recorded");
    expect(has_event(events, "process", "whispercpp"),
           "whisper process event should be recorded");
    expect(has_event(events, "llm_segment", "chat_completion"),
           "LLM segment event should be recorded");
}

void test_real_pipeline_skips_zero_duration_segments_when_exporting_srt() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "zero-duration.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_zero_duration_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");
    options.export_ja_srt = true;

    vt::RunResult result = vt::run_pipeline(options);

    const std::string ja_srt = read_file(result.plan.ja_srt_path);
    const std::string zh_srt = read_file(result.plan.zh_srt_path);
    expect(ja_srt.find(u8"こんにちは") != std::string::npos,
           "Japanese SRT should keep valid source segments");
    expect(ja_srt.find(u8"大丈夫？") != std::string::npos,
           "Japanese SRT should keep valid source segments after a zero-duration segment");
    expect(ja_srt.find(u8"はい") == std::string::npos,
           "Japanese SRT should skip zero-duration source segments");
    expect(zh_srt.find(u8"你好") != std::string::npos,
           "zh-TW SRT should keep valid translated segments");
    expect(read_file(result.plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl")
               .find("\"id\":\"seg_000002\"") != std::string::npos,
           "translation artifact should preserve raw segment data for resume");

    vt::JobDb db = vt::JobDb::open(result.plan.job_db_path);
    expect(db.stage_status("export") == vt::StageStatus::Succeeded, "export stage should succeed");
}

void test_real_pipeline_reruns_invalid_translated_resume_artifact() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "repair.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");

    vt::RunResult first = vt::run_pipeline(options);

    const fs::path translated_jsonl =
        first.plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl";
    std::vector<vt::JsonlSegment> stale_segments = vt::read_segments_jsonl(translated_jsonl);
    stale_segments[0].target_text = "";
    vt::write_segments_jsonl(translated_jsonl, stale_segments);
    write_file(first.plan.zh_srt_path, "1\n00:00:01,000 --> 00:00:02,500\n\n");

    (void)vt::run_pipeline(options);

    expect(read_file(first.plan.zh_srt_path).find(u8"你好") != std::string::npos,
           "resume should rerun translation and export when translated JSONL is empty");
}

void test_real_pipeline_reruns_hash_mismatched_translated_artifact() {
    fs::path dir = make_case_dir();
    fs::path input = dir / "hash-repair.mp4";
    fs::path workspace_root = dir / "translate-output";
    fs::path fake_ffmpeg = dir / "fake-ffmpeg";
    fs::path fake_whisper = dir / "fake-whisper";
    fs::path fake_curl = dir / "fake-curl";
    fs::path fake_model = dir / "model.bin";
    write_file(input, "fake mp4 bytes");
    write_file(fake_model, "fake model");
    write_success_ffmpeg_script(fake_ffmpeg);
    write_success_whisper_script(fake_whisper);
    write_success_curl_script(fake_curl);

    vt::RunOptions options;
    options.input_path = input;
    options.workspace_root = workspace_root;
    options.fixture = false;
    options.resume = true;
    options.ffmpeg_executable = fake_ffmpeg;
    options.whisper_executable = fake_whisper;
    options.whisper_model = fake_model;
    options.curl_executable = fake_curl;
    options.translator_endpoint = vt::plan_ollama_translator("qwen3.8:27b");

    vt::RunResult first = vt::run_pipeline(options);

    const fs::path translated_jsonl =
        first.plan.workspace_dir / "artifacts" / "translated.zh-TW.jsonl";
    std::vector<vt::JsonlSegment> tampered_segments = vt::read_segments_jsonl(translated_jsonl);
    tampered_segments[0].target_text = "bad data";
    vt::write_segments_jsonl(translated_jsonl, tampered_segments);
    write_file(first.plan.zh_srt_path,
               "1\n00:00:01,000 --> 00:00:02,500\nbad data\n");

    (void)vt::run_pipeline(options);

    const std::string repaired_srt = read_file(first.plan.zh_srt_path);
    expect(repaired_srt.find(u8"你好") != std::string::npos,
           "resume should rerun translation when translated JSONL hash changed");
    expect(repaired_srt.find("bad data") == std::string::npos,
           "rerun should replace stale translated SRT content");
}

}  // namespace

int main() {
    try {
        test_fixture_pipeline_writes_expected_outputs_and_state();
        test_fixture_pipeline_can_export_japanese_srt_when_requested();
        test_fixture_pipeline_can_resume_without_changing_outputs();
        test_stage_handlers_run_fixture_pipeline_incrementally();
        test_stage_queue_worker_runs_fixture_pipeline_incrementally();
        test_stage_queue_reuses_artifacts_and_cleans_attempt_generations();
        test_whole_queue_drain_skips_existing_subtitle_and_reports_json();
        test_strict_whole_job_succeeds_and_reports_logical_and_canonical_paths();
        test_strict_whole_job_skips_only_an_existing_regular_subtitle();
        test_retranslation_recomputes_completed_results_and_preserves_subtitle_on_failure();
        test_strict_whole_job_rejects_non_regular_adjacent_subtitle_entries();
        test_strict_descriptor_pin_rejects_a_swap_after_path_validation_before_open();
        test_strict_descriptor_pin_keeps_input_bytes_and_reopens_publication_safely();
        test_strict_publication_anchor_uses_dirfd_relative_commit_operations();
        test_strict_worker_feeds_ffmpeg_from_the_pinned_input_descriptor();
        test_strict_submission_rejects_a_symlink_swap_before_queue_mutation();
        test_strict_worker_rejects_a_parent_symlink_swap_before_pipeline();
        test_strict_worker_rejects_root_and_input_inode_replacement();
        test_strict_worker_revalidates_during_publication_after_pipeline_swap();
        test_queue_status_json_escapes_control_bytes_in_task_errors();
        test_queue_status_json_paginates_beneath_a_stable_high_watermark();
        test_queue_worker_restores_submitted_runtime_options();
        test_managed_queue_worker_uses_runtime_endpoint_and_reports_policy();
        test_pinned_queue_worker_ignores_managed_runtime_endpoint();
        test_legacy_endpoint_policy_inference_is_narrow();
        test_managed_queue_worker_uses_runtime_route_model();
        test_whole_worker_renews_lease_during_pipeline();
        test_whole_worker_spawns_repeatedly_while_lease_renewal_thread_is_active();
        test_bulk_publication_does_not_hold_queue_writer_lock();
        test_no_resume_lost_attempt_cannot_mutate_canonical_audio();
        test_stage_queue_no_resume_copies_audio_for_private_downstream_attempts();
        test_whole_worker_cancels_pipeline_after_losing_lease();
        test_worker_forwards_outer_cancellation_to_nested_process_group();
        test_whole_worker_preserves_subtitle_created_during_pipeline();
        test_reclaimed_worker_cannot_overwrite_replacement_checkpoints();
        test_real_pipeline_cleans_completed_audio_and_resumes_without_rerunning_audio();
        test_real_pipeline_can_keep_completed_audio_for_debugging();
        test_real_pipeline_wires_external_adapters();
        test_real_pipeline_skips_zero_duration_segments_when_exporting_srt();
        test_real_pipeline_reruns_invalid_translated_resume_artifact();
        test_real_pipeline_reruns_hash_mismatched_translated_artifact();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
