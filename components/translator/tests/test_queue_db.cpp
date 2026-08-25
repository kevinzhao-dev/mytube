#include "queue_db.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_queue_db_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void execute_sqlite(sqlite3* db, const char* sql) {
    char* error = nullptr;
    const int result = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    const std::string message = error ? error : "sqlite execution failed";
    sqlite3_free(error);
    expect(result == SQLITE_OK, message);
}

std::string sqlite_query_plan(const fs::path& database_path,
                              const std::string& sql) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &db) == SQLITE_OK,
           "query-plan database should open");
    sqlite3_stmt* statement = nullptr;
    expect(sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK,
           "query-plan statement should prepare");
    std::string details;
    while (true) {
        const int result = sqlite3_step(statement);
        if (result == SQLITE_DONE) break;
        expect(result == SQLITE_ROW, "query-plan statement should execute");
        const unsigned char* detail = sqlite3_column_text(statement, 3);
        if (detail != nullptr) {
            details += reinterpret_cast<const char*>(detail);
            details += '\n';
        }
    }
    sqlite3_finalize(statement);
    expect(sqlite3_close(db) == SQLITE_OK,
           "query-plan database should close");
    return details;
}

std::int64_t query_int64(const fs::path& database_path,
                         const std::string& sql) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &db) == SQLITE_OK,
           "scalar-query database should open");
    sqlite3_stmt* statement = nullptr;
    expect(sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK,
           "scalar-query statement should prepare");
    expect(sqlite3_step(statement) == SQLITE_ROW,
           "scalar-query statement should return one row");
    const std::int64_t value = sqlite3_column_int64(statement, 0);
    expect(sqlite3_step(statement) == SQLITE_DONE,
           "scalar-query statement should return exactly one row");
    sqlite3_finalize(statement);
    expect(sqlite3_close(db) == SQLITE_OK,
           "scalar-query database should close");
    return value;
}

void test_enqueue_creates_job_and_initial_task() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/a.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "stage";
    spec.options_json = "{\"fixture\":true}";

    vt::QueueJob job = db.enqueue_job(spec);
    expect(job.id > 0, "job ID should be assigned");
    expect(job.status == "queued", "new job should be queued");

    std::vector<vt::QueueTask> tasks = db.tasks_for_job(job.id);
    expect(tasks.size() == 1, "stage mode should create the first audio task");
    expect(tasks[0].stage == "audio", "first task should be audio");
    expect(tasks[0].status == "queued", "first task should be queued");
}

void test_enqueue_persists_canonical_containment_contract_fields() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/library/real/clip.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    spec.containment.policy = "canonical-v1";
    spec.containment.logical_input_path = "/library/link/clip.mp4";
    spec.containment.permitted_library_root = "/library";
    spec.containment.permitted_library_root_device = "16777234";
    spec.containment.permitted_library_root_inode = "9007199254740993";
    spec.containment.input_device = "16777234";
    spec.containment.input_inode = "9007199254740995";

    const vt::QueueJob inserted = db.enqueue_job(spec);
    const vt::QueueJob read = *db.job(inserted.id);
    const vt::QueueJob listed = db.jobs().front();
    for (const vt::QueueJob* job : {&inserted, &read, &listed}) {
        expect(job->input_path == spec.input_path,
               "strict jobs should persist the canonical input as execution input");
        expect(job->containment.policy == "canonical-v1", "policy should round-trip");
        expect(job->containment.logical_input_path == "/library/link/clip.mp4",
               "logical UI path should round-trip separately");
        expect(job->containment.permitted_library_root == "/library",
               "canonical root should round-trip");
        expect(job->containment.permitted_library_root_device == "16777234",
               "root device should round-trip as text");
        expect(job->containment.permitted_library_root_inode == "9007199254740993",
               "large root inode should round-trip without precision loss");
        expect(job->containment.input_device == "16777234",
               "input device should round-trip as text");
        expect(job->containment.input_inode == "9007199254740995",
               "large input inode should round-trip without precision loss");
    }
}

void test_enqueue_deduplicates_active_job_for_same_input() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/a.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";

    vt::QueueJob first = db.enqueue_job(spec);
    vt::QueueJob second = db.enqueue_job(spec);
    expect(first.id == second.id, "active duplicate should return existing job");
    expect(db.jobs().size() == 1, "only one active job should exist");
}

vt::QueueJobSpec strict_spec(const fs::path& workspace,
                             const std::string& input,
                             const std::string& logical_input) {
    vt::QueueJobSpec spec;
    spec.input_path = input;
    spec.workspace_root = workspace.string();
    spec.mode = "whole";
    spec.options_json = "{}";
    spec.containment.policy = "canonical-v1";
    spec.containment.logical_input_path = logical_input;
    spec.containment.permitted_library_root = "/library";
    spec.containment.permitted_library_root_device = "1";
    spec.containment.permitted_library_root_inode = "2";
    spec.containment.input_device = "1";
    spec.containment.input_inode = "3";
    return spec;
}

void expect_strict_contract_conflict(vt::QueueDb& db,
                                     const vt::QueueJobSpec& spec,
                                     const std::string& context) {
    bool rejected = false;
    try {
        (void)db.enqueue_job(spec);
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find(
                       "containment:job_contract_conflict:") != std::string::npos;
    }
    expect(rejected, context + " should reject with a stable contract conflict");
}

void test_strict_enqueue_never_reuses_an_incompatible_active_job() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    const fs::path workspace = dir / "workspace";

    vt::QueueJobSpec legacy_whole;
    legacy_whole.input_path = "/library/legacy-whole.mp4";
    legacy_whole.workspace_root = workspace.string();
    legacy_whole.mode = "whole";
    legacy_whole.options_json = "{}";
    (void)db.enqueue_job(legacy_whole);
    expect_strict_contract_conflict(
        db,
        strict_spec(workspace,
                    legacy_whole.input_path,
                    "/library/logical-legacy-whole.mp4"),
        "a strict submission colliding with a permissive whole job");

    vt::QueueJobSpec legacy_stage;
    legacy_stage.input_path = "/library/legacy-stage.mp4";
    legacy_stage.workspace_root = workspace.string();
    legacy_stage.mode = "stage";
    legacy_stage.options_json = "{}";
    (void)db.enqueue_job(legacy_stage);
    expect_strict_contract_conflict(
        db,
        strict_spec(workspace,
                    legacy_stage.input_path,
                    "/library/logical-legacy-stage.mp4"),
        "a strict whole submission colliding with a stage job");

    vt::QueueJobSpec first_strict = strict_spec(
        workspace,
        "/library/strict.mp4",
        "/library/alias-one/strict.mp4");
    const vt::QueueJob first = db.enqueue_job(first_strict);
    const vt::QueueJob equivalent = db.enqueue_job(first_strict);
    expect(first.id == equivalent.id,
           "an identical strict contract should still deduplicate atomically");

    vt::QueueJobSpec managed_strict = strict_spec(
        workspace,
        "/library/policy.mp4",
        "/library/alias/policy.mp4");
    managed_strict.options_json =
        R"({"translator_endpoint_policy":"managed"})";
    const vt::QueueJob managed = db.enqueue_job(managed_strict);
    expect(managed.options_json == managed_strict.options_json,
           "endpoint policy should round-trip in the persisted execution contract");
    vt::QueueJobSpec pinned_strict = managed_strict;
    pinned_strict.options_json =
        R"({"translator_endpoint_policy":"pinned"})";
    expect_strict_contract_conflict(
        db,
        pinned_strict,
        "strict submissions with different endpoint policies");

    vt::QueueJobSpec mismatched_strict = first_strict;
    mismatched_strict.containment.logical_input_path =
        "/library/alias-two/strict.mp4";
    expect_strict_contract_conflict(
        db,
        mismatched_strict,
        "strict submissions with different captured contracts");
    expect(db.jobs().size() == 4,
           "contract conflicts must not create a second active job");
}

void test_concurrent_enqueue_deduplicates_across_two_connections() {
    fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb observer = vt::QueueDb::open(database_path);
    observer.initialize();
    vt::QueueDb first_connection = vt::QueueDb::open(database_path);
    first_connection.initialize();
    vt::QueueDb second_connection = vt::QueueDb::open(database_path);
    second_connection.initialize();

    sqlite3* blocker = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &blocker) == SQLITE_OK,
           "write blocker should open the queue database");
    execute_sqlite(blocker, "PRAGMA journal_mode = WAL;");
    execute_sqlite(blocker, "BEGIN IMMEDIATE;");

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/concurrent.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";

    std::promise<void> start;
    std::shared_future<void> start_gate = start.get_future().share();
    std::promise<void> first_ready;
    std::promise<void> second_ready;
    std::future<void> first_ready_future = first_ready.get_future();
    std::future<void> second_ready_future = second_ready.get_future();
    auto first = std::async(
        std::launch::async,
        [connection = std::move(first_connection), spec, start_gate,
         ready = std::move(first_ready)]() mutable {
            ready.set_value();
            start_gate.wait();
            return connection.enqueue_job(spec);
        });
    auto second = std::async(
        std::launch::async,
        [connection = std::move(second_connection), spec, start_gate,
         ready = std::move(second_ready)]() mutable {
            ready.set_value();
            start_gate.wait();
            return connection.enqueue_job(spec);
        });
    first_ready_future.wait();
    second_ready_future.wait();
    start.set_value();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    execute_sqlite(blocker, "COMMIT;");
    expect(sqlite3_close(blocker) == SQLITE_OK,
           "write blocker should close cleanly");

    const vt::QueueJob first_job = first.get();
    const vt::QueueJob second_job = second.get();
    expect(first_job.id == second_job.id,
           "concurrent duplicate submissions should return the same active job");
    expect(observer.jobs().size() == 1,
           "concurrent duplicate submissions should create one job row");
    expect(observer.tasks_for_job(first_job.id).size() == 1,
           "concurrent duplicate submissions should create one initial task");
}

void test_enqueue_rolls_back_job_when_initial_task_insert_fails() {
    fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "fault-injection database should open");
    execute_sqlite(
        raw_db,
        "CREATE TRIGGER fail_initial_task_insert "
        "BEFORE INSERT ON queue_tasks BEGIN "
        "SELECT RAISE(ABORT, 'forced task insert failure'); END;");
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "fault-injection database should close");

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/rollback.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    bool failed = false;
    try {
        (void)db.enqueue_job(spec);
    } catch (const std::runtime_error&) {
        failed = true;
    }

    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "fault-injection database should reopen");
    execute_sqlite(raw_db, "DROP TRIGGER fail_initial_task_insert;");
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "fault-injection database should close after trigger removal");

    expect(failed, "injected initial-task failure should surface to the caller");
    expect(db.jobs().empty(),
           "failed initial-task insertion must not leave an orphan queue job");

    const vt::QueueJob recovered = db.enqueue_job(spec);
    expect(db.tasks_for_job(recovered.id).size() == 1,
           "submission should recover after the failed transaction rolls back");
}

void test_enqueue_does_not_deduplicate_against_orphan_active_job() {
    fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/orphan.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "orphan fixture database should open");
    sqlite3_stmt* insert = nullptr;
    expect(sqlite3_prepare_v2(
               raw_db,
               "INSERT INTO queue_jobs "
               "(input_path, workspace_root, mode, status, options_json, "
               "created_at_ms, updated_at_ms) "
               "VALUES (?, ?, 'whole', 'queued', '{}', 1, 1);",
               -1,
               &insert,
               nullptr) == SQLITE_OK,
           "orphan job insert should prepare");
    sqlite3_bind_text(insert, 1, spec.input_path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(insert, 2, spec.workspace_root.c_str(), -1, SQLITE_TRANSIENT);
    expect(sqlite3_step(insert) == SQLITE_DONE,
           "orphan job insert should execute");
    const std::int64_t orphan_id = sqlite3_last_insert_rowid(raw_db);
    sqlite3_finalize(insert);
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "orphan fixture database should close");

    const vt::QueueJob submitted = db.enqueue_job(spec);
    expect(submitted.id != orphan_id,
           "an active job without actionable tasks must not deduplicate new work");
    expect(db.tasks_for_job(submitted.id).size() == 1,
           "replacement submission should have an actionable initial task");
}

void test_web_status_pages_return_only_latest_terminal_and_active_whole_jobs() {
    const fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    const fs::path workspace = dir / "workspace";

    vt::QueueJobSpec legacy;
    legacy.input_path = "/library/repeated.mp4";
    legacy.workspace_root = workspace.string();
    legacy.mode = "whole";
    legacy.options_json = "{}";

    const vt::QueueJob older_terminal = db.enqueue_job(legacy);
    const vt::QueueTask older_task =
        *db.lease_next_task("older-worker", {"whole"}, 300000);
    expect(db.skip_task(older_task.id,
                        "older-worker",
                        older_task.lease_generation,
                        "subtitle_exists"),
           "older terminal fixture should finish");

    for (int index = 0; index < 300; ++index) {
        const vt::QueueJob history = db.enqueue_job(legacy);
        const std::string worker = "history-worker-" + std::to_string(index);
        const vt::QueueTask history_task =
            *db.lease_next_task(worker, {"whole"}, 300000);
        expect(db.skip_task(history_task.id,
                            worker,
                            history_task.lease_generation,
                            "subtitle_exists"),
               "large terminal history fixture should finish");
        expect(history.id > older_terminal.id,
               "history fixture IDs should advance monotonically");
    }

    const vt::QueueJob latest_terminal = db.enqueue_job(legacy);
    const vt::QueueTask failed_task =
        *db.lease_next_task("failed-worker", {"whole"}, 300000);
    expect(db.fail_task(failed_task.id,
                        "failed-worker",
                        failed_task.lease_generation,
                        "fixture failure",
                        1,
                        0),
           "latest terminal fixture should fail");

    vt::QueueJobSpec first_active = strict_spec(
        workspace,
        "/library/canonical-a.mp4",
        "/library/logical.mp4");
    first_active.containment.input_inode = "31";
    const vt::QueueJob active_a = db.enqueue_job(first_active);
    vt::QueueJobSpec second_active = first_active;
    second_active.input_path = "/library/canonical-b.mp4";
    second_active.containment.input_inode = "32";
    const vt::QueueJob active_b = db.enqueue_job(second_active);

    vt::QueueJobSpec stage = legacy;
    stage.input_path = "/library/stage-only.mp4";
    stage.mode = "stage";
    (void)db.enqueue_job(stage);

    std::vector<vt::QueueStatusEntry> entries;
    std::optional<vt::QueueStatusCursor> cursor;
    bool inserted_after_snapshot = false;
    do {
        const vt::QueueStatusPage page = db.web_status_page(2, cursor);
        expect(page.entries.size() <= 2,
               "machine status should never exceed its requested page size");
        entries.insert(entries.end(), page.entries.begin(), page.entries.end());
        cursor = page.next_cursor;
        if (!inserted_after_snapshot) {
            vt::QueueJobSpec later = legacy;
            later.input_path = "/library/after-snapshot.mp4";
            (void)db.enqueue_job(later);
            inserted_after_snapshot = true;
        }
    } while (cursor.has_value());

    const std::vector<std::int64_t> expected_ids{
        latest_terminal.id,
        active_a.id,
        active_b.id,
    };
    std::vector<std::int64_t> actual_ids;
    std::set<std::int64_t> unique_ids;
    for (const vt::QueueStatusEntry& entry : entries) {
        actual_ids.push_back(entry.job.id);
        unique_ids.insert(entry.job.id);
        expect(entry.tasks.size() == 1,
               "each relevant whole job should carry its task without a follow-up query");
    }
    expect(actual_ids == expected_ids,
           "pages should contain the newest terminal and every active whole job in id order");
    expect(unique_ids.size() == entries.size(),
           "keyset pages should contain no duplicate job IDs");
    expect(std::find(actual_ids.begin(), actual_ids.end(), older_terminal.id) ==
               actual_ids.end(),
           "older terminal history should not appear in machine status");
    expect(entries[1].job.containment.logical_input_path == "/library/logical.mp4",
           "strict jobs should preserve their logical Web mapping");
    expect(entries[1].job.input_path == "/library/canonical-a.mp4",
           "strict jobs should preserve their canonical execution path");
}

void test_status_cursor_keeps_pre_watermark_terminal_when_projection_advances() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    vt::QueueJobSpec spec;
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    spec.input_path = "/library/page-prefix.mp4";
    const vt::QueueJob prefix = db.enqueue_job(spec);
    spec.input_path = "/library/projection-advanced.mp4";
    const vt::QueueJob snapshotted_terminal = db.enqueue_job(spec);

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "cursor terminal fixture should open");
    std::string finish =
        "UPDATE queue_tasks SET status = 'succeeded' WHERE job_id = " +
        std::to_string(snapshotted_terminal.id) + ";"
        "UPDATE queue_jobs SET status = 'succeeded' WHERE id = " +
        std::to_string(snapshotted_terminal.id) + ";";
    execute_sqlite(raw_db, finish.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "cursor terminal fixture should close");

    const vt::QueueStatusPage first = db.web_status_page(1);
    expect(first.entries.size() == 1 && first.entries.front().job.id == prefix.id,
           "first cursor page should stop before the snapshotted terminal");
    expect(first.next_cursor.has_value(),
           "first cursor page should expose a continuation");

    for (int index = 0; index < 3; ++index) {
        const vt::QueueJob post_watermark = db.enqueue_job(spec);
        expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
               "post-watermark terminal fixture should open");
        finish =
            "UPDATE queue_tasks SET status = 'succeeded' WHERE job_id = " +
            std::to_string(post_watermark.id) + ";"
            "UPDATE queue_jobs SET status = 'succeeded' WHERE id = " +
            std::to_string(post_watermark.id) + ";";
        execute_sqlite(raw_db, finish.c_str());
        expect(sqlite3_close(raw_db) == SQLITE_OK,
               "post-watermark terminal fixture should close");
    }
    spec.input_path = "/library/entirely-post-watermark.mp4";
    const vt::QueueJob new_key = db.enqueue_job(spec);
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "new post-watermark key fixture should open");
    finish =
        "UPDATE queue_tasks SET status = 'succeeded' WHERE job_id = " +
        std::to_string(new_key.id) + ";"
        "UPDATE queue_jobs SET status = 'succeeded' WHERE id = " +
        std::to_string(new_key.id) + ";";
    execute_sqlite(raw_db, finish.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "new post-watermark key fixture should close");

    const vt::QueueStatusPage second =
        db.web_status_page(1, first.next_cursor);
    expect(second.entries.size() == 1 &&
               second.entries.front().job.id == snapshotted_terminal.id,
           "cursor continuation should retain the latest terminal beneath its watermark");
    expect(!second.next_cursor.has_value(),
           "pre-watermark terminal should complete the cursor traversal");
}

void test_deleting_latest_terminal_restores_projected_predecessor() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/library/deleted-latest.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    const vt::QueueJob predecessor = db.enqueue_job(spec);
    vt::QueueTask task = *db.lease_next_task("predecessor", {"whole"}, 300000);
    expect(db.skip_task(task.id,
                        "predecessor",
                        task.lease_generation,
                        "subtitle_exists"),
           "predecessor fixture should finish");
    const vt::QueueJob deleted_latest = db.enqueue_job(spec);
    task = *db.lease_next_task("latest", {"whole"}, 300000);
    expect(db.skip_task(task.id,
                        "latest",
                        task.lease_generation,
                        "subtitle_exists"),
           "latest fixture should finish");

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "delete fixture database should open");
    const std::string deletion =
        "DELETE FROM queue_jobs WHERE id = " +
        std::to_string(deleted_latest.id) + ";";
    execute_sqlite(raw_db, deletion.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "delete fixture database should close");

    const vt::QueueStatusPage page = db.web_status_page(100);
    expect(page.entries.size() == 1,
           "deleting the projected terminal should retain one terminal for its path");
    expect(page.entries.front().job.id == predecessor.id,
           "deleting the projected terminal should restore the previous terminal job");
}

void test_terminal_history_mapping_tracks_insert_and_terminal_transitions() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/library/history-transition.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    const vt::QueueJob job = db.enqueue_job(spec);
    const vt::QueueTask task =
        *db.lease_next_task("history-transition", {"whole"}, 300000);
    expect(db.skip_task(task.id,
                        "history-transition",
                        task.lease_generation,
                        "subtitle_exists"),
           "history transition fixture should finish");
    expect(query_int64(
               database_path,
               "SELECT COUNT(*) FROM queue_terminal_job_history WHERE job_id = " +
                   std::to_string(job.id) + ";") == 1,
           "a terminal whole job should be recorded in durable history");

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "history transition fixture should reopen");
    const std::string make_active =
        "UPDATE queue_jobs SET status = 'queued' WHERE id = " +
        std::to_string(job.id) + ";";
    execute_sqlite(raw_db, make_active.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "history transition fixture should close");
    expect(query_int64(
               database_path,
               "SELECT COUNT(*) FROM queue_terminal_job_history WHERE job_id = " +
                   std::to_string(job.id) + ";") == 0,
           "a terminal-to-active transition should remove the durable history row");

    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "history nonterminal fixture should reopen");
    const std::string make_non_whole =
        "UPDATE queue_jobs SET status = 'succeeded', mode = 'stage' WHERE id = " +
        std::to_string(job.id) + ";";
    execute_sqlite(raw_db, make_non_whole.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "history nonterminal fixture should close");
    expect(query_int64(
               database_path,
               "SELECT COUNT(*) FROM queue_terminal_job_history WHERE job_id = " +
                   std::to_string(job.id) + ";") == 0,
           "a terminal non-whole job should stay outside durable history");
}

void test_initialize_backfills_latest_terminal_projection_once_and_reopens() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    std::int64_t latest_id = 0;
    {
        vt::QueueDb db = vt::QueueDb::open(database_path);
        db.initialize();
        vt::QueueJobSpec spec;
        spec.input_path = "/library/legacy-history.mp4";
        spec.workspace_root = (dir / "workspace").string();
        spec.mode = "whole";
        spec.options_json = "{}";
        for (int index = 0; index < 3; ++index) {
            const vt::QueueJob job = db.enqueue_job(spec);
            const std::string worker = "legacy-worker-" + std::to_string(index);
            const vt::QueueTask task =
                *db.lease_next_task(worker, {"whole"}, 300000);
            expect(db.skip_task(task.id,
                                worker,
                                task.lease_generation,
                                "subtitle_exists"),
                   "legacy history fixture should finish");
            latest_id = job.id;
        }
    }

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "legacy projection fixture should open");
    execute_sqlite(raw_db, "DROP TRIGGER queue_latest_terminal_after_insert;");
    execute_sqlite(raw_db, "DROP TRIGGER queue_latest_terminal_after_update;");
    execute_sqlite(raw_db, "DROP TRIGGER queue_latest_terminal_after_delete;");
    execute_sqlite(raw_db, "DROP TABLE queue_latest_terminal_jobs;");
    execute_sqlite(raw_db, "DROP TABLE IF EXISTS queue_terminal_job_history;");
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "legacy projection fixture should close");

    {
        vt::QueueDb migrated = vt::QueueDb::open(database_path);
        migrated.initialize();
        const vt::QueueStatusPage page = migrated.web_status_page(100);
        expect(page.entries.size() == 1,
               "first initialize should backfill one latest terminal per path");
        expect(page.entries.front().job.id == latest_id,
               "backfill should select the newest legacy terminal");
        expect(query_int64(database_path,
                           "SELECT COUNT(*) FROM queue_terminal_job_history;") == 3,
               "first initialize should atomically backfill all legacy terminal history");
    }
    {
        vt::QueueDb reopened = vt::QueueDb::open(database_path);
        reopened.initialize();
        const vt::QueueStatusPage page = reopened.web_status_page(100);
        expect(page.entries.size() == 1 && page.entries.front().job.id == latest_id,
               "a reopen should preserve the existing terminal projection");
        expect(query_int64(database_path,
                           "SELECT COUNT(*) FROM queue_terminal_job_history;") == 3,
               "a reopen should preserve durable terminal history without duplication");
    }
}

void test_reopen_does_not_rewrite_terminal_projection_schema() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    {
        vt::QueueDb db = vt::QueueDb::open(database_path);
        db.initialize();
    }
    const std::int64_t schema_version_before =
        query_int64(database_path, "PRAGMA schema_version;");

    {
        vt::QueueDb reopened = vt::QueueDb::open(database_path);
        reopened.initialize();
    }

    expect(query_int64(database_path, "PRAGMA schema_version;") ==
               schema_version_before,
           "steady-state initialize must not rewrite trigger or index schema");
}

void test_terminal_projection_tracks_logical_key_updates() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();
    const fs::path workspace = dir / "workspace";

    vt::QueueJobSpec first = strict_spec(
        workspace,
        "/library/update-canonical-a.mp4",
        "/library/update-old-logical.mp4");
    first.containment.input_inode = "41";
    const vt::QueueJob predecessor = db.enqueue_job(first);
    vt::QueueTask task = *db.lease_next_task("update-a", {"whole"}, 300000);
    expect(db.skip_task(task.id,
                        "update-a",
                        task.lease_generation,
                        "subtitle_exists"),
           "key-update predecessor should finish");

    vt::QueueJobSpec second = first;
    second.input_path = "/library/update-canonical-b.mp4";
    second.containment.input_inode = "42";
    const vt::QueueJob moved = db.enqueue_job(second);
    task = *db.lease_next_task("update-b", {"whole"}, 300000);
    expect(db.skip_task(task.id,
                        "update-b",
                        task.lease_generation,
                        "subtitle_exists"),
           "key-update latest should finish");

    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "key-update fixture should open");
    const std::string update =
        "UPDATE queue_jobs SET logical_input_path = "
        "'/library/update-new-logical.mp4' WHERE id = " +
        std::to_string(moved.id) + ";";
    execute_sqlite(raw_db, update.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "key-update fixture should close");

    const vt::QueueStatusPage page = db.web_status_page(100);
    expect(page.entries.size() == 2,
           "moving the projected terminal should restore its old-key predecessor");
    expect(page.entries[0].job.id == predecessor.id &&
               page.entries[1].job.id == moved.id,
           "key update should retain both relevant terminal identities");
    expect(page.entries[0].job.containment.logical_input_path ==
               "/library/update-old-logical.mp4",
           "old display key should point to its terminal predecessor");
    expect(page.entries[1].job.containment.logical_input_path ==
               "/library/update-new-logical.mp4",
           "updated terminal should project under its new display key");
}

void test_machine_status_and_terminal_recompute_use_bounded_indexes() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    const std::string predecessor_plan = sqlite_query_plan(
        database_path,
        "EXPLAIN QUERY PLAN "
        "SELECT job_id FROM queue_terminal_job_history AS historic "
        "INDEXED BY idx_queue_terminal_history_key_id "
        "WHERE historic.display_input_path = '/library/explain.mp4' "
        "AND historic.job_id <= 1000 ORDER BY historic.job_id DESC LIMIT 1;");
    expect(predecessor_plan.find(
               "SEARCH historic USING COVERING INDEX "
               "idx_queue_terminal_history_key_id "
               "(display_input_path=? AND job_id<?)") != std::string::npos,
           "cursor fallback should search durable history by display key and job bound");
    expect(predecessor_plan.find("SCAN historic") == std::string::npos,
           "cursor fallback must not scan terminal history");
    expect(predecessor_plan.find("USE TEMP B-TREE") == std::string::npos,
           "cursor fallback index should satisfy descending job order without a temp sort");

    const std::string page_plan = sqlite_query_plan(
        database_path,
        "EXPLAIN QUERY PLAN "
        "WITH relevant_ids(id) AS ("
        "SELECT id FROM queue_jobs INDEXED BY idx_queue_jobs_machine_active "
        "WHERE mode = 'whole' AND status IN ('queued', 'running') AND id <= 1000 "
        "UNION SELECT job_id FROM queue_latest_terminal_jobs WHERE job_id <= 1000 "
        "UNION SELECT (SELECT historic.job_id "
        "FROM queue_terminal_job_history AS historic "
        "INDEXED BY idx_queue_terminal_history_key_id "
        "WHERE historic.display_input_path = latest.display_input_path "
        "AND historic.job_id <= 1000 ORDER BY historic.job_id DESC LIMIT 1) "
        "FROM queue_latest_terminal_jobs AS latest WHERE latest.job_id > 1000"
        "), page_ids(id) AS ("
        "SELECT id FROM relevant_ids WHERE id > 0 ORDER BY id LIMIT 101"
        ") SELECT jobs.id, tasks.id FROM page_ids "
        "JOIN queue_jobs AS jobs ON jobs.id = page_ids.id "
        "LEFT JOIN queue_tasks AS tasks ON tasks.job_id = jobs.id "
        "ORDER BY jobs.id, tasks.id;");
    expect(page_plan.find("idx_queue_jobs_machine_active") != std::string::npos,
           "steady-state active status lookup should use its bounded index");
    expect(page_plan.find("SCAN queue_jobs") == std::string::npos,
           "steady-state machine status must not scan terminal queue history");
    expect(page_plan.find("idx_queue_terminal_history_key_id") !=
               std::string::npos,
           "cursor fallback should use an indexed predecessor lookup per advanced key");
    expect(page_plan.find("SCAN historic") == std::string::npos,
           "cursor fallback must search by key instead of scanning terminal history");
    expect(page_plan.find("idx_queue_tasks_job_id_id") != std::string::npos,
           "the page query should join tasks through its persistent job index");
    expect(page_plan.find("AUTOMATIC") == std::string::npos,
           "the page query must not build a transient task-history index");
    expect(page_plan.find("SCAN tasks") == std::string::npos,
           "the page query must not scan task history");

    const std::string recompute_plan = sqlite_query_plan(
        database_path,
        "EXPLAIN QUERY PLAN SELECT job_id FROM queue_terminal_job_history "
        "WHERE display_input_path = '/library/explain.mp4' "
        "ORDER BY job_id DESC LIMIT 1;");
    expect(recompute_plan.find("idx_queue_terminal_history_key_id") !=
               std::string::npos &&
               recompute_plan.find("SEARCH queue_terminal_job_history") !=
                   std::string::npos,
           "terminal old-key recompute should search durable history by display key");
}

void test_lease_next_task_marks_running() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/a.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "stage";
    spec.options_json = "{}";
    vt::QueueJob job = db.enqueue_job(spec);

    std::optional<vt::QueueTask> leased =
        db.lease_next_task("asr-worker-1", {"audio", "asr", "translate", "export"}, 30000);
    expect(leased.has_value(), "worker should lease a task");
    expect(leased->job_id == job.id, "leased task should belong to job");
    expect(leased->stage == "audio", "audio task should be leased first");
    expect(leased->status == "running", "leased task should be running");

    std::optional<vt::QueueTask> second =
        db.lease_next_task("asr-worker-2", {"audio", "asr", "translate", "export"}, 30000);
    expect(!second.has_value(), "running task should not be leased twice");
}

void test_complete_audio_enqueues_asr() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/a.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "stage";
    spec.options_json = "{}";
    vt::QueueJob job = db.enqueue_job(spec);
    vt::QueueTask audio =
        *db.lease_next_task("worker-1", {"audio", "asr", "translate", "export"}, 30000);

    expect(db.complete_task(audio.id, "worker-1", audio.lease_generation),
           "the owning worker should complete its task");

    std::vector<vt::QueueTask> tasks = db.tasks_for_job(job.id);
    bool saw_asr = false;
    for (const vt::QueueTask& task : tasks) {
        if (task.stage == "asr" && task.status == "queued") {
            saw_asr = true;
        }
    }
    expect(saw_asr, "ASR task should be queued after audio succeeds");
}

void test_failed_task_retries_then_fails_job() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = "/clips/a.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "stage";
    spec.options_json = "{}";
    vt::QueueJob job = db.enqueue_job(spec);
    vt::QueueTask task =
        *db.lease_next_task("worker-1", {"audio", "asr", "translate", "export"}, 30000);

    expect(db.fail_task(
               task.id, "worker-1", task.lease_generation, "boom", 2, 0),
           "the owning worker should schedule its retry");
    vt::QueueTask retry = db.tasks_for_job(job.id)[0];
    expect(retry.status == "queued", "task should be queued for retry");
    expect(retry.attempt == 1, "attempt should increment after first failure");

    retry = *db.lease_next_task("worker-1", {"audio", "asr", "translate", "export"}, 30000);
    expect(db.fail_task(
               retry.id, "worker-1", retry.lease_generation, "boom again", 2, 0),
           "the owning worker should fail its exhausted task");

    vt::QueueJob failed = db.job(job.id).value();
    expect(failed.status == "failed", "job should fail after max attempts");
}

void test_worker_heartbeat_lists_active_workers() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();

    db.record_worker_heartbeat("worker-a", {"audio", "asr"});

    std::vector<vt::QueueWorker> workers = db.active_workers(60000);
    expect(workers.size() == 1, "recent worker heartbeat should be active");
    expect(workers[0].worker_id == "worker-a", "active worker ID should round-trip");
    expect(workers[0].stages == "audio,asr", "active worker stages should round-trip");
}

void test_skip_task_finishes_job_without_next_stage() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/skip.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    const vt::QueueJob job = db.enqueue_job(spec);
    const vt::QueueTask task = *db.lease_next_task("web-worker", {"whole"}, 300000);

    expect(db.skip_task(
               task.id, "web-worker", task.lease_generation, "subtitle_exists"),
           "the owning worker should skip its task");

    const vt::QueueJob completed = *db.job(job.id);
    expect(completed.status == "succeeded", "skipped job should succeed");
    expect(completed.disposition == "subtitle_exists", "skip disposition should persist");
    const std::vector<vt::QueueTask> finished_tasks = db.tasks_for_job(job.id);
    expect(finished_tasks.size() == 1, "skip should not enqueue another task");
    expect(finished_tasks.front().status == "succeeded",
           "skipped task should enter its terminal succeeded state");
    expect(finished_tasks.front().worker_id.empty(),
           "skipped task should clear its lease owner");
    expect(finished_tasks.front().leased_until_ms == 0,
           "skipped task should clear its lease deadline");
    expect(finished_tasks.front().lease_generation == task.lease_generation,
           "skipping should preserve the generation that fenced finalization");
}

void test_release_tasks_for_worker_requeues_only_owned_running_tasks() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/owned.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    const vt::QueueJob owned = db.enqueue_job(spec);
    const vt::QueueTask leased = *db.lease_next_task("web-worker", {"whole"}, 300000);

    spec.input_path = "/clips/other.mp4";
    const vt::QueueJob other = db.enqueue_job(spec);
    const vt::QueueTask other_leased = *db.lease_next_task("other-worker", {"whole"}, 300000);

    expect(db.release_tasks_for_worker("web-worker") == 1, "one lease should release");
    const vt::QueueTask released = db.tasks_for_job(leased.job_id).front();
    expect(released.status == "queued", "released task should be queued");
    expect(released.worker_id.empty(), "released task should clear worker");
    expect(released.leased_until_ms == 0, "released task should clear lease");
    expect(released.lease_generation == leased.lease_generation,
           "release should preserve the generation of the abandoned lease");
    expect(db.job(owned.id)->status == "queued",
           "the owning job should return to queued state after release");
    const vt::QueueTask reacquired =
        *db.lease_next_task("replacement-worker", {"whole"}, 300000);
    expect(reacquired.id == released.id,
           "the released task should be available to a replacement worker");
    expect(reacquired.worker_id == "replacement-worker",
           "the replacement lease should record its new owner");
    expect(reacquired.lease_generation == released.lease_generation + 1,
           "the next lease should advance the released task's fencing generation");
    const vt::QueueTask still_leased = db.tasks_for_job(other.id).front();
    expect(still_leased.id == other_leased.id, "other task should remain the same task");
    expect(still_leased.status == "running", "other worker lease should remain running");
    expect(still_leased.worker_id == "other-worker", "other worker lease should remain owned");
}

void test_incomplete_tasks_are_filtered_by_worker_stages() {
    fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/whole.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    db.enqueue_job(spec);
    expect(db.has_incomplete_tasks_for_stages({"whole"}),
           "whole worker should see queued whole work");
    expect(!db.has_incomplete_tasks_for_stages({"audio", "asr"}),
           "stage worker should ignore whole work");

    const vt::QueueTask leased = *db.lease_next_task("whole-worker", {"whole"}, 300000);
    expect(db.fail_task(leased.id,
                        "whole-worker",
                        leased.lease_generation,
                        "retry later",
                        2,
                        300000),
           "the owning worker should schedule its delayed retry");
    expect(db.has_incomplete_tasks_for_stages({"whole"}),
           "whole worker should see delayed queued retries");
}

void expire_task_lease(const fs::path& database_path, std::int64_t task_id) {
    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "queue database should open for lease expiry fixture");
    const std::string sql =
        "UPDATE queue_tasks SET leased_until_ms = 0 WHERE id = " +
        std::to_string(task_id) + ";";
    execute_sqlite(raw_db, sql.c_str());
    expect(sqlite3_close(raw_db) == SQLITE_OK,
           "queue database should close after lease expiry fixture");
}

struct ReclaimedTaskFixture {
    fs::path database_path;
    vt::QueueDb db;
    vt::QueueJob job;
    vt::QueueTask task;
};

ReclaimedTaskFixture make_reclaimed_task_fixture(const std::string& input_path) {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    vt::QueueJobSpec spec;
    spec.input_path = input_path;
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    spec.options_json = "{}";
    const vt::QueueJob job = db.enqueue_job(spec);
    const vt::QueueTask original =
        *db.lease_next_task("stale-worker", {"whole"}, 300000);
    expire_task_lease(database_path, original.id);
    const vt::QueueTask reclaimed =
        *db.lease_next_task("current-worker", {"whole"}, 300000);
    return ReclaimedTaskFixture{
        database_path, std::move(db), job, reclaimed};
}

void expect_current_worker_still_owns(const ReclaimedTaskFixture& fixture,
                                      const std::string& context) {
    const vt::QueueTask current = fixture.db.tasks_for_job(fixture.job.id).front();
    expect(current.status == "running", context + " should leave the task running");
    expect(current.worker_id == "current-worker",
           context + " should preserve the current owner");
    expect(fixture.db.job(fixture.job.id)->status == "running",
           context + " should preserve the running job");
}

void test_stale_worker_cannot_complete_reclaimed_task() {
    ReclaimedTaskFixture fixture =
        make_reclaimed_task_fixture("/clips/stale-complete.mp4");

    expect(!fixture.db.complete_task(
               fixture.task.id, "stale-worker", fixture.task.lease_generation),
           "stale completion should report lost ownership");

    expect_current_worker_still_owns(fixture, "stale completion");
}

void test_stale_worker_cannot_fail_reclaimed_task() {
    ReclaimedTaskFixture fixture =
        make_reclaimed_task_fixture("/clips/stale-fail.mp4");

    expect(!fixture.db.fail_task(fixture.task.id,
                                 "stale-worker",
                                 fixture.task.lease_generation,
                                 "obsolete failure",
                                 1,
                                 0),
           "stale failure should report lost ownership");

    expect_current_worker_still_owns(fixture, "stale failure");
    expect(fixture.db.tasks_for_job(fixture.job.id).front().attempt == 0,
           "stale failure should not increment attempts");
}

void test_stale_worker_cannot_skip_reclaimed_task() {
    ReclaimedTaskFixture fixture =
        make_reclaimed_task_fixture("/clips/stale-skip.mp4");

    expect(!fixture.db.skip_task(fixture.task.id,
                                 "stale-worker",
                                 fixture.task.lease_generation,
                                 "subtitle_exists"),
           "stale skip should report lost ownership");

    expect_current_worker_still_owns(fixture, "stale skip");
    expect(fixture.db.job(fixture.job.id)->disposition.empty(),
           "stale skip should not set a disposition");
}

void test_task_lease_renewal_requires_current_worker_ownership() {
    const fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/renew.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    const vt::QueueJob job = db.enqueue_job(spec);
    const vt::QueueTask task =
        *db.lease_next_task("lease-owner", {"whole"}, 20);

    expect(db.renew_task_lease(
               task.id, "lease-owner", task.lease_generation, 300000),
           "current owner should renew a running task");
    expect(!db.renew_task_lease(
               task.id, "other-worker", task.lease_generation, 300000),
           "non-owner should not renew a running task");
    const vt::QueueTask renewed = db.tasks_for_job(job.id).front();
    expect(renewed.worker_id == "lease-owner", "renewal should preserve ownership");
    expect(renewed.leased_until_ms > task.leased_until_ms,
           "renewal should extend the lease deadline");
}

void test_lease_generation_fences_reclaimed_task_for_reused_worker_id() {
    const fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/reused-worker.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    const vt::QueueJob job = db.enqueue_job(spec);

    const vt::QueueTask stale =
        *db.lease_next_task("reused-worker", {"whole"}, 300000);
    expire_task_lease(database_path, stale.id);
    const vt::QueueTask current =
        *db.lease_next_task("reused-worker", {"whole"}, 300000);

    expect(current.lease_generation == stale.lease_generation + 1,
           "every lease acquisition should advance its fencing generation");
    bool stale_action_ran = false;
    expect(!db.with_task_ownership(
               stale.id,
               "reused-worker",
               stale.lease_generation,
               [&] { stale_action_ran = true; }),
           "an old generation must not enter the ownership publication fence");
    expect(!stale_action_ran,
           "a stale generation's fenced action must not run");
    expect(!db.renew_task_lease(
               stale.id, "reused-worker", stale.lease_generation, 300000),
           "an old generation must not renew a reclaimed lease");
    expect(!db.complete_task(
               stale.id, "reused-worker", stale.lease_generation),
           "an old generation must not complete a reclaimed lease");

    bool current_action_ran = false;
    expect(db.with_task_ownership(
               current.id,
               "reused-worker",
               current.lease_generation,
               [&] { current_action_ran = true; }),
           "the current generation should enter the ownership publication fence");
    expect(current_action_ran,
           "the current generation's fenced action should run");
    expect(db.tasks_for_job(job.id).front().lease_generation ==
               current.lease_generation,
           "fenced actions should preserve the current generation");
}

void test_fenced_finalization_commits_action_and_terminal_state_together() {
    const fs::path dir = make_case_dir();
    vt::QueueDb db = vt::QueueDb::open(dir / "queue.sqlite");
    db.initialize();
    vt::QueueJobSpec spec;
    spec.input_path = "/clips/fenced-finalization.mp4";
    spec.workspace_root = (dir / "workspace").string();
    spec.mode = "whole";
    const vt::QueueJob job = db.enqueue_job(spec);
    const vt::QueueTask task =
        *db.lease_next_task("finalizing-worker", {"whole"}, 300000);

    bool publication_ran = false;
    expect(db.finalize_task_with_ownership(
               task.id,
               "finalizing-worker",
               task.lease_generation,
               [&]() -> std::optional<std::string> {
                   publication_ran = true;
                   return std::nullopt;
               }),
           "the current owner should publish and finalize in one fence");
    expect(publication_ran,
           "current ownership should permit the publication action");
    expect(db.tasks_for_job(job.id).front().status == "succeeded",
           "fenced finalization should complete the task");
    expect(db.job(job.id)->status == "succeeded",
           "fenced finalization should complete the whole job");

    bool stale_publication_ran = false;
    expect(!db.finalize_task_with_ownership(
               task.id,
               "finalizing-worker",
               task.lease_generation,
               [&]() -> std::optional<std::string> {
                   stale_publication_ran = true;
                   return std::nullopt;
               }),
           "a terminal task should reject a stale publication action");
    expect(!stale_publication_ran,
           "a rejected finalization must not run its publication action");
}

void test_initialize_migrates_existing_queue_jobs_without_losing_rows() {
    fs::path dir = make_case_dir();
    const fs::path database_path = dir / "queue.sqlite";
    sqlite3* raw_db = nullptr;
    expect(sqlite3_open(database_path.string().c_str(), &raw_db) == SQLITE_OK,
           "legacy database should open");
    execute_sqlite(raw_db,
                   "CREATE TABLE queue_jobs ("
                   "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                   "input_path TEXT NOT NULL,"
                   "workspace_root TEXT NOT NULL,"
                   "mode TEXT NOT NULL,"
                   "status TEXT NOT NULL,"
                   "options_json TEXT NOT NULL,"
                   "created_at_ms INTEGER NOT NULL,"
                   "updated_at_ms INTEGER NOT NULL,"
                   "finished_at_ms INTEGER"
                   ");");
    execute_sqlite(raw_db,
                   "INSERT INTO queue_jobs "
                   "(input_path, workspace_root, mode, status, options_json, created_at_ms, "
                   "updated_at_ms) VALUES "
                   "('/clips/legacy.mp4', '/workspace', 'whole', 'queued', '{}', 1, 1);");
    execute_sqlite(raw_db,
                   "CREATE TABLE queue_tasks ("
                   "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                   "job_id INTEGER NOT NULL REFERENCES queue_jobs(id) ON DELETE CASCADE,"
                   "stage TEXT NOT NULL,"
                   "status TEXT NOT NULL,"
                   "worker_id TEXT,"
                   "attempt INTEGER NOT NULL DEFAULT 0,"
                   "available_at_ms INTEGER NOT NULL,"
                   "leased_until_ms INTEGER NOT NULL DEFAULT 0,"
                   "error TEXT,"
                   "created_at_ms INTEGER NOT NULL,"
                   "updated_at_ms INTEGER NOT NULL"
                   ");");
    execute_sqlite(raw_db,
                   "INSERT INTO queue_tasks "
                   "(job_id, stage, status, available_at_ms, leased_until_ms, "
                   "created_at_ms, updated_at_ms) "
                   "VALUES (1, 'whole', 'queued', 0, 0, 1, 1);");
    expect(sqlite3_close(raw_db) == SQLITE_OK, "legacy database should close");

    vt::QueueDb db = vt::QueueDb::open(database_path);
    db.initialize();

    const vt::QueueJob migrated = *db.job(1);
    expect(migrated.input_path == "/clips/legacy.mp4", "migration should preserve job rows");
    expect(migrated.disposition.empty(), "migration should default disposition to empty");
    expect(migrated.containment.policy.empty(),
           "legacy jobs should remain explicitly outside strict containment policy");
    expect(migrated.containment.logical_input_path.empty(),
           "legacy jobs should not invent a logical Web path during migration");
    const vt::QueueTask migrated_task = db.tasks_for_job(1).front();
    expect(migrated_task.lease_generation == 0,
           "migration should initialize existing task generations without losing rows");
    const vt::QueueTask leased =
        *db.lease_next_task("migration-worker", {"whole"}, 300000);
    expect(leased.lease_generation == 1,
           "the first post-migration lease should advance the generation");
}

int main() {
    try {
        test_enqueue_creates_job_and_initial_task();
        test_enqueue_persists_canonical_containment_contract_fields();
        test_enqueue_deduplicates_active_job_for_same_input();
        test_strict_enqueue_never_reuses_an_incompatible_active_job();
        test_concurrent_enqueue_deduplicates_across_two_connections();
        test_enqueue_rolls_back_job_when_initial_task_insert_fails();
        test_enqueue_does_not_deduplicate_against_orphan_active_job();
        test_web_status_pages_return_only_latest_terminal_and_active_whole_jobs();
        test_status_cursor_keeps_pre_watermark_terminal_when_projection_advances();
        test_deleting_latest_terminal_restores_projected_predecessor();
        test_terminal_history_mapping_tracks_insert_and_terminal_transitions();
        test_initialize_backfills_latest_terminal_projection_once_and_reopens();
        test_reopen_does_not_rewrite_terminal_projection_schema();
        test_terminal_projection_tracks_logical_key_updates();
        test_machine_status_and_terminal_recompute_use_bounded_indexes();
        test_lease_next_task_marks_running();
        test_complete_audio_enqueues_asr();
        test_failed_task_retries_then_fails_job();
        test_worker_heartbeat_lists_active_workers();
        test_skip_task_finishes_job_without_next_stage();
        test_release_tasks_for_worker_requeues_only_owned_running_tasks();
        test_incomplete_tasks_are_filtered_by_worker_stages();
        test_initialize_migrates_existing_queue_jobs_without_losing_rows();
        test_stale_worker_cannot_complete_reclaimed_task();
        test_stale_worker_cannot_fail_reclaimed_task();
        test_stale_worker_cannot_skip_reclaimed_task();
        test_task_lease_renewal_requires_current_worker_ownership();
        test_lease_generation_fences_reclaimed_task_for_reused_worker_id();
        test_fenced_finalization_commits_action_and_terminal_state_together();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
    return 0;
}
