#include "job_db.h"
#include "process_runner.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

fs::path source_dir() {
    return fs::path(VIDEO_TRANSLATOR_SOURCE_DIR);
}

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_show_performance_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void record_event(vt::JobDb& db, vt::PerformanceEvent event) {
    db.record_performance_event(event);
}

void write_fixture_db(const fs::path& db_path) {
    vt::JobDb db = vt::JobDb::open(db_path);
    db.initialize();

    vt::PerformanceEvent asr;
    asr.kind = "stage";
    asr.name = "asr";
    asr.status = "succeeded";
    asr.started_at_ms = 1000;
    asr.duration_ms = 1200;
    asr.item_count = 2;
    record_event(db, asr);

    vt::PerformanceEvent translate;
    translate.kind = "stage";
    translate.name = "translate";
    translate.status = "succeeded";
    translate.started_at_ms = 2500;
    translate.duration_ms = 2500;
    translate.item_count = 2;
    record_event(db, translate);

    vt::PerformanceEvent whisper;
    whisper.kind = "process";
    whisper.name = "whispercpp";
    whisper.status = "succeeded";
    whisper.started_at_ms = 1000;
    whisper.duration_ms = 1200;
    whisper.provider = "whispercpp";
    whisper.model = "ggml-large-v3-turbo.bin";
    whisper.item_count = 2;
    record_event(db, whisper);

    vt::PerformanceEvent first;
    first.kind = "llm_segment";
    first.name = "chat_completion";
    first.status = "succeeded";
    first.started_at_ms = 3000;
    first.duration_ms = 300;
    first.provider = "llamacpp";
    first.model = "qwen3.8-27b-local";
    first.segment_id = "seg_000001";
    first.prompt_tokens = 20;
    first.completion_tokens = 6;
    first.total_tokens = 26;
    first.tokens_per_second = 20.0;
    first.token_source = "estimated";
    record_event(db, first);

    vt::PerformanceEvent second = first;
    second.started_at_ms = 3400;
    second.duration_ms = 500;
    second.segment_id = "seg_000002";
    second.prompt_tokens = 24;
    second.completion_tokens = 10;
    second.total_tokens = 34;
    second.tokens_per_second = 20.0;
    record_event(db, second);
}

vt::ProcessResult run_script(std::initializer_list<std::string> args) {
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args.push_back((source_dir() / "scripts" / "run.sh").string());
    command.args.push_back("performance");
    for (const std::string& arg : args) {
        command.args.push_back(arg);
    }
    return vt::run_process(command);
}

void test_help_prints_usage() {
    vt::ProcessResult result = run_script({"--help"});

    expect(result.exit_code == 0, "--help should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("Usage:") != std::string::npos,
           "help should include usage");
    expect(result.stdout_text.find("--db") != std::string::npos,
           "help should include explicit database option");
    expect(result.stdout_text.find("--workspace-root") != std::string::npos,
           "help should include workspace discovery option");
}

void test_prints_summary_from_explicit_database() {
    fs::path dir = make_case_dir();
    fs::path db_path = dir / "job.sqlite";
    write_fixture_db(db_path);

    vt::ProcessResult result = run_script({"--plain", "--db", db_path.string()});

    expect(result.exit_code == 0, "script should print metrics: " + result.stderr_text);
    expect(result.stdout_text.find("Performance Summary") != std::string::npos,
           "summary should have a title");
    expect(result.stdout_text.find("Stage timings") != std::string::npos,
           "summary should include stage timings");
    expect(result.stdout_text.find("asr") != std::string::npos,
           "summary should include ASR stage");
    expect(result.stdout_text.find("Whisper") != std::string::npos,
           "summary should include Whisper section");
    expect(result.stdout_text.find("ggml-large-v3-turbo.bin") != std::string::npos,
           "summary should include Whisper model");
    expect(result.stdout_text.find("LLM") != std::string::npos,
           "summary should include LLM section");
    expect(result.stdout_text.find("llamacpp / qwen3.8-27b-local") != std::string::npos,
           "summary should include LLM provider and model");
    expect(result.stdout_text.find("Tokens/sec") != std::string::npos,
           "summary should include throughput");
    expect(result.stdout_text.find("20.00") != std::string::npos,
           "summary should include calculated tokens/sec");
    expect(result.stdout_text.find("seg_000002") != std::string::npos,
           "summary should include slowest segment");
    expect(result.stdout_text.find("\033[") == std::string::npos,
           "plain output should not include ANSI color escapes");
}

void test_finds_latest_database_in_workspace() {
    fs::path dir = make_case_dir();
    fs::path db_path = dir / "workspace" / "latest-job" / "job.sqlite";
    write_fixture_db(db_path);

    vt::ProcessResult result = run_script({"--plain", "--workspace-root", (dir / "workspace").string()});

    expect(result.exit_code == 0, "script should find latest database: " + result.stderr_text);
    expect(result.stdout_text.find(db_path.string()) != std::string::npos,
           "summary should show selected database path");
    expect(result.stdout_text.find("Segments") != std::string::npos,
           "summary should include LLM segment count");
}

}  // namespace

int main() {
    try {
        test_help_prints_usage();
        test_prints_summary_from_explicit_database();
        test_finds_latest_database_in_workspace();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
