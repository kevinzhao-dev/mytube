#include "job_db.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_job_db_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_stage_status_persists_after_reopen() {
    fs::path dir = make_case_dir();
    fs::path db_path = dir / "job.sqlite";

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        db.initialize();
        db.upsert_job("/clips/sample.mp4", "abc123");
        expect(db.stage_status("asr") == vt::StageStatus::Planned,
               "new stage should default to planned");
        db.set_stage_status("asr", vt::StageStatus::Running);
        db.set_stage_status("asr", vt::StageStatus::Succeeded);
    }

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        expect(db.stage_status("asr") == vt::StageStatus::Succeeded,
               "stage status should persist after reopen");
    }
}

void test_artifact_record_persists_after_reopen() {
    fs::path dir = make_case_dir();
    fs::path db_path = dir / "job.sqlite";

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        db.initialize();
        db.upsert_job("/clips/sample.mp4", "abc123");
        db.record_artifact("ja_srt", "/clips/sample.ja.srt", "hash-ja");
    }

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        const auto artifact = db.artifact("ja_srt");
        expect(artifact.has_value(), "artifact should be found after reopen");
        expect(artifact->path == "/clips/sample.ja.srt", "artifact path should persist");
        expect(artifact->content_hash == "hash-ja", "artifact hash should persist");
    }
}

void test_status_string_round_trip() {
    expect(vt::stage_status_from_string("planned") == vt::StageStatus::Planned,
           "planned should parse");
    expect(std::string(vt::stage_status_to_string(vt::StageStatus::Partial)) == "partial",
           "partial should serialize");
}

void test_performance_event_persists_after_reopen() {
    fs::path dir = make_case_dir();
    fs::path db_path = dir / "job.sqlite";

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        db.initialize();
        vt::PerformanceEvent event;
        event.kind = "llm_segment";
        event.name = "chat_completion";
        event.status = "succeeded";
        event.started_at_ms = 1000;
        event.duration_ms = 250;
        event.provider = "llamacpp";
        event.model = "qwen3.8-27b-local";
        event.segment_id = "seg_000001";
        event.prompt_tokens = 20;
        event.completion_tokens = 6;
        event.total_tokens = 26;
        event.tokens_per_second = 24.0;
        event.token_source = "estimated";
        db.record_performance_event(event);
    }

    {
        vt::JobDb db = vt::JobDb::open(db_path);
        db.initialize();
        std::vector<vt::PerformanceEvent> events = db.performance_events();
        expect(events.size() == 1, "one performance event should persist");
        expect(events[0].kind == "llm_segment", "event kind should persist");
        expect(events[0].duration_ms.value() == 250, "duration should persist");
        expect(events[0].tokens_per_second.value() == 24.0, "throughput should persist");
        expect(events[0].token_source == "estimated", "token source should persist");
    }
}

}  // namespace

int main() {
    try {
        test_stage_status_persists_after_reopen();
        test_artifact_record_persists_after_reopen();
        test_status_string_round_trip();
        test_performance_event_persists_after_reopen();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
