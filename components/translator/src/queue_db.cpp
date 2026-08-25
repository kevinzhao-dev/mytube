#include "queue_db.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace vt {
namespace {

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : statement_(nullptr) {
        if (sqlite3_prepare_v2(db, sql, -1, &statement_, nullptr) != SQLITE_OK) {
            throw std::runtime_error("sqlite prepare failed: " + std::string(sqlite3_errmsg(db)));
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    ~Statement() {
        sqlite3_finalize(statement_);
    }

    sqlite3_stmt* get() {
        return statement_;
    }

private:
    sqlite3_stmt* statement_;
};

std::int64_t epoch_ms_now() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void exec(sqlite3* db, const char* sql) {
    char* error = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &error) != SQLITE_OK) {
        std::string message = error ? error : "unknown sqlite error";
        sqlite3_free(error);
        throw std::runtime_error("sqlite exec failed: " + message);
    }
}

void bind_text(sqlite3_stmt* statement, int index, const std::string& value) {
    if (sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        throw std::runtime_error("sqlite bind text failed");
    }
}

void bind_nullable_text(sqlite3_stmt* statement, int index, const std::string& value) {
    if (value.empty()) {
        if (sqlite3_bind_null(statement, index) != SQLITE_OK) {
            throw std::runtime_error("sqlite bind null failed");
        }
        return;
    }
    bind_text(statement, index, value);
}

void bind_int64(sqlite3_stmt* statement, int index, std::int64_t value) {
    if (sqlite3_bind_int64(statement, index, value) != SQLITE_OK) {
        throw std::runtime_error("sqlite bind int64 failed");
    }
}

void step_done(sqlite3* db, sqlite3_stmt* statement) {
    if (sqlite3_step(statement) != SQLITE_DONE) {
        throw std::runtime_error("sqlite step failed: " + std::string(sqlite3_errmsg(db)));
    }
}

std::string column_text_or_empty(sqlite3_stmt* statement, int index) {
    if (sqlite3_column_type(statement, index) == SQLITE_NULL) {
        return "";
    }
    return reinterpret_cast<const char*>(sqlite3_column_text(statement, index));
}

QueueJob read_job(sqlite3_stmt* statement) {
    QueueJob job;
    job.id = sqlite3_column_int64(statement, 0);
    job.input_path = column_text_or_empty(statement, 1);
    job.workspace_root = column_text_or_empty(statement, 2);
    job.mode = column_text_or_empty(statement, 3);
    job.status = column_text_or_empty(statement, 4);
    job.options_json = column_text_or_empty(statement, 5);
    job.disposition = column_text_or_empty(statement, 6);
    job.containment.policy = column_text_or_empty(statement, 7);
    job.containment.logical_input_path = column_text_or_empty(statement, 8);
    job.containment.permitted_library_root = column_text_or_empty(statement, 9);
    job.containment.permitted_library_root_device = column_text_or_empty(statement, 10);
    job.containment.permitted_library_root_inode = column_text_or_empty(statement, 11);
    job.containment.input_device = column_text_or_empty(statement, 12);
    job.containment.input_inode = column_text_or_empty(statement, 13);
    return job;
}

QueueTask read_task(sqlite3_stmt* statement, int offset = 0) {
    QueueTask task;
    task.id = sqlite3_column_int64(statement, offset + 0);
    task.job_id = sqlite3_column_int64(statement, offset + 1);
    task.stage = column_text_or_empty(statement, offset + 2);
    task.status = column_text_or_empty(statement, offset + 3);
    task.worker_id = column_text_or_empty(statement, offset + 4);
    task.attempt = sqlite3_column_int64(statement, offset + 5);
    task.available_at_ms = sqlite3_column_int64(statement, offset + 6);
    task.leased_until_ms = sqlite3_column_int64(statement, offset + 7);
    task.error = column_text_or_empty(statement, offset + 8);
    task.lease_generation = sqlite3_column_int64(statement, offset + 9);
    return task;
}

bool table_exists(sqlite3* db, const std::string& name) {
    Statement statement(
        db,
        "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ? LIMIT 1;");
    bind_text(statement.get(), 1, name);
    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) return true;
    if (result == SQLITE_DONE) return false;
    throw std::runtime_error(
        "sqlite table lookup failed: " + std::string(sqlite3_errmsg(db)));
}

QueueWorker read_worker(sqlite3_stmt* statement) {
    QueueWorker worker;
    worker.worker_id = column_text_or_empty(statement, 0);
    worker.stages = column_text_or_empty(statement, 1);
    worker.heartbeat_at_ms = sqlite3_column_int64(statement, 2);
    return worker;
}

std::string join_stages(const std::vector<std::string>& stages) {
    std::ostringstream out;
    for (std::size_t index = 0; index < stages.size(); ++index) {
        if (index > 0) {
            out << ",";
        }
        out << stages[index];
    }
    return out.str();
}

bool contains_stage(const std::vector<std::string>& stages, const std::string& stage) {
    return std::find(stages.begin(), stages.end(), stage) != stages.end();
}

std::string initial_stage_for_mode(const std::string& mode) {
    if (mode == "stage") {
        return "audio";
    }
    if (mode == "whole") {
        return "whole";
    }
    throw std::invalid_argument("invalid queue mode: " + mode);
}

std::optional<std::string> next_stage_after(const std::string& stage) {
    if (stage == "audio") {
        return "asr";
    }
    if (stage == "asr") {
        return "translate";
    }
    if (stage == "translate") {
        return "export";
    }
    if (stage == "whole" || stage == "export") {
        return std::nullopt;
    }
    throw std::invalid_argument("unknown queue task stage: " + stage);
}

std::optional<QueueJob> find_active_job(sqlite3* db, const QueueJobSpec& spec) {
    Statement statement(
        db,
        "SELECT jobs.id, jobs.input_path, jobs.workspace_root, jobs.mode, jobs.status, "
        "jobs.options_json, COALESCE(jobs.disposition, ''), "
        "COALESCE(jobs.containment_policy, ''), "
        "COALESCE(jobs.logical_input_path, ''), "
        "COALESCE(jobs.permitted_library_root, ''), "
        "COALESCE(jobs.permitted_library_root_device, ''), "
        "COALESCE(jobs.permitted_library_root_inode, ''), "
        "COALESCE(jobs.input_device, ''), COALESCE(jobs.input_inode, '') "
        "FROM queue_jobs AS jobs "
        "WHERE jobs.input_path = ? AND jobs.workspace_root = ? "
        "AND jobs.status IN ('queued', 'running') "
        "AND EXISTS ("
        "SELECT 1 FROM queue_tasks AS tasks "
        "WHERE tasks.job_id = jobs.id AND tasks.status IN ('queued', 'running')"
        ") "
        "ORDER BY jobs.id ASC LIMIT 1;");
    bind_text(statement.get(), 1, spec.input_path);
    bind_text(statement.get(), 2, spec.workspace_root);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        return read_job(statement.get());
    }
    if (result == SQLITE_DONE) {
        return std::nullopt;
    }
    throw std::runtime_error("sqlite active job lookup failed: " + std::string(sqlite3_errmsg(db)));
}

bool same_containment_contract(const QueueContainmentContract& left,
                               const QueueContainmentContract& right) {
    return left.policy == right.policy &&
           left.logical_input_path == right.logical_input_path &&
           left.permitted_library_root == right.permitted_library_root &&
           left.permitted_library_root_device ==
               right.permitted_library_root_device &&
           left.permitted_library_root_inode ==
               right.permitted_library_root_inode &&
           left.input_device == right.input_device &&
           left.input_inode == right.input_inode;
}

bool strict_duplicate_is_compatible(const QueueJob& existing,
                                    const QueueJobSpec& requested) {
    return existing.mode == requested.mode &&
           existing.options_json == requested.options_json &&
           same_containment_contract(existing.containment,
                                     requested.containment);
}

QueueJob find_job_by_id(sqlite3* db, std::int64_t id) {
    Statement statement(
        db,
        "SELECT id, input_path, workspace_root, mode, status, options_json, "
        "COALESCE(disposition, ''), COALESCE(containment_policy, ''), "
        "COALESCE(logical_input_path, ''), COALESCE(permitted_library_root, ''), "
        "COALESCE(permitted_library_root_device, ''), "
        "COALESCE(permitted_library_root_inode, ''), COALESCE(input_device, ''), "
        "COALESCE(input_inode, '') "
        "FROM queue_jobs WHERE id = ?;");
    bind_int64(statement.get(), 1, id);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        return read_job(statement.get());
    }
    if (result == SQLITE_DONE) {
        throw std::runtime_error("queue job not found: " + std::to_string(id));
    }
    throw std::runtime_error("sqlite job lookup failed: " + std::string(sqlite3_errmsg(db)));
}

QueueTask find_task_by_id(sqlite3* db, std::int64_t id) {
    Statement statement(
        db,
        "SELECT id, job_id, stage, status, worker_id, attempt, available_at_ms, "
        "leased_until_ms, error, lease_generation "
        "FROM queue_tasks WHERE id = ?;");
    bind_int64(statement.get(), 1, id);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        return read_task(statement.get());
    }
    if (result == SQLITE_DONE) {
        throw std::runtime_error("queue task not found: " + std::to_string(id));
    }
    throw std::runtime_error("sqlite task lookup failed: " + std::string(sqlite3_errmsg(db)));
}

bool task_exists_for_stage(sqlite3* db, std::int64_t job_id, const std::string& stage) {
    Statement statement(db, "SELECT 1 FROM queue_tasks WHERE job_id = ? AND stage = ? LIMIT 1;");
    bind_int64(statement.get(), 1, job_id);
    bind_text(statement.get(), 2, stage);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        return true;
    }
    if (result == SQLITE_DONE) {
        return false;
    }
    throw std::runtime_error("sqlite task exists lookup failed: " + std::string(sqlite3_errmsg(db)));
}

bool finalize_task_transaction(
    sqlite3* db,
    std::int64_t task_id,
    const std::string& worker_id,
    std::int64_t lease_generation,
    bool require_unexpired_lease,
    const std::function<std::optional<std::string>()>& action) {
    exec(db, "BEGIN IMMEDIATE;");
    try {
        const std::int64_t now = epoch_ms_now();
        const QueueTask task = find_task_by_id(db, task_id);
        if (task.status != "running" || task.worker_id != worker_id ||
            task.lease_generation != lease_generation ||
            (require_unexpired_lease && task.leased_until_ms < now)) {
            exec(db, "COMMIT;");
            return false;
        }

        const std::optional<std::string> disposition = action();
        Statement update_task(
            db,
            "UPDATE queue_tasks SET status = 'succeeded', worker_id = NULL, "
            "leased_until_ms = 0, error = NULL, updated_at_ms = ? "
            "WHERE id = ? AND status = 'running' AND worker_id = ? "
            "AND lease_generation = ?;");
        bind_int64(update_task.get(), 1, now);
        bind_int64(update_task.get(), 2, task_id);
        bind_text(update_task.get(), 3, worker_id);
        bind_int64(update_task.get(), 4, lease_generation);
        step_done(db, update_task.get());
        if (sqlite3_changes(db) != 1) {
            exec(db, "COMMIT;");
            return false;
        }

        if (disposition.has_value()) {
            Statement finish_job(
                db,
                "UPDATE queue_jobs SET status = 'succeeded', disposition = ?, "
                "updated_at_ms = ?, finished_at_ms = ? WHERE id = ?;");
            bind_text(finish_job.get(), 1, *disposition);
            bind_int64(finish_job.get(), 2, now);
            bind_int64(finish_job.get(), 3, now);
            bind_int64(finish_job.get(), 4, task.job_id);
            step_done(db, finish_job.get());
        } else {
            const std::optional<std::string> next_stage =
                next_stage_after(task.stage);
            if (next_stage.has_value()) {
                if (!task_exists_for_stage(db, task.job_id, *next_stage)) {
                    Statement insert_next(
                        db,
                        "INSERT INTO queue_tasks (job_id, stage, status, "
                        "available_at_ms, leased_until_ms, created_at_ms, "
                        "updated_at_ms) VALUES (?, ?, 'queued', ?, 0, ?, ?);");
                    bind_int64(insert_next.get(), 1, task.job_id);
                    bind_text(insert_next.get(), 2, *next_stage);
                    bind_int64(insert_next.get(), 3, now);
                    bind_int64(insert_next.get(), 4, now);
                    bind_int64(insert_next.get(), 5, now);
                    step_done(db, insert_next.get());
                }

                Statement update_job(
                    db,
                    "UPDATE queue_jobs SET status = 'running', updated_at_ms = ? "
                    "WHERE id = ?;");
                bind_int64(update_job.get(), 1, now);
                bind_int64(update_job.get(), 2, task.job_id);
                step_done(db, update_job.get());
            } else {
                Statement finish_job(
                    db,
                    "UPDATE queue_jobs SET status = 'succeeded', updated_at_ms = ?, "
                    "finished_at_ms = ? WHERE id = ?;");
                bind_int64(finish_job.get(), 1, now);
                bind_int64(finish_job.get(), 2, now);
                bind_int64(finish_job.get(), 3, task.job_id);
                step_done(db, finish_job.get());
            }
        }

        exec(db, "COMMIT;");
        return true;
    } catch (...) {
        exec(db, "ROLLBACK;");
        throw;
    }
}

}  // namespace

QueueDb QueueDb::open(const std::filesystem::path& path) {
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    sqlite3* db = nullptr;
    if (sqlite3_open(path.string().c_str(), &db) != SQLITE_OK) {
        std::string message = db ? sqlite3_errmsg(db) : "unknown sqlite open error";
        sqlite3_close(db);
        throw std::runtime_error("cannot open queue database: " + message);
    }

    return QueueDb(db);
}

QueueDb::QueueDb(QueueDb&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}

QueueDb& QueueDb::operator=(QueueDb&& other) noexcept {
    if (this != &other) {
        sqlite3_close(db_);
        db_ = std::exchange(other.db_, nullptr);
    }
    return *this;
}

QueueDb::~QueueDb() {
    sqlite3_close(db_);
}

void QueueDb::initialize() {
    exec(db_, "PRAGMA foreign_keys = ON;");
    exec(db_, "PRAGMA busy_timeout = 5000;");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS queue_jobs ("
         "id INTEGER PRIMARY KEY AUTOINCREMENT,"
         "input_path TEXT NOT NULL,"
         "workspace_root TEXT NOT NULL,"
         "mode TEXT NOT NULL,"
         "status TEXT NOT NULL,"
         "options_json TEXT NOT NULL,"
         "disposition TEXT,"
         "containment_policy TEXT,"
         "logical_input_path TEXT,"
         "permitted_library_root TEXT,"
         "permitted_library_root_device TEXT,"
         "permitted_library_root_inode TEXT,"
         "input_device TEXT,"
         "input_inode TEXT,"
         "created_at_ms INTEGER NOT NULL,"
         "updated_at_ms INTEGER NOT NULL,"
         "finished_at_ms INTEGER"
         ");");
    const std::vector<std::string> additive_job_columns = {
        "disposition",
        "containment_policy",
        "logical_input_path",
        "permitted_library_root",
        "permitted_library_root_device",
        "permitted_library_root_inode",
        "input_device",
        "input_inode",
    };
    std::vector<std::string> existing_job_columns;
    {
        Statement table_info(db_, "PRAGMA table_info(queue_jobs);");
        while (true) {
            const int result = sqlite3_step(table_info.get());
            if (result == SQLITE_DONE) break;
            if (result != SQLITE_ROW) {
                throw std::runtime_error("sqlite queue_jobs schema lookup failed: " +
                                         std::string(sqlite3_errmsg(db_)));
            }
            existing_job_columns.push_back(column_text_or_empty(table_info.get(), 1));
        }
    }
    for (const std::string& column : additive_job_columns) {
        if (std::find(existing_job_columns.begin(), existing_job_columns.end(), column) ==
            existing_job_columns.end()) {
            const std::string sql =
                "ALTER TABLE queue_jobs ADD COLUMN " + column + " TEXT;";
            exec(db_, sql.c_str());
        }
    }
    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const bool projection_exists =
            table_exists(db_, "queue_latest_terminal_jobs");
        const bool terminal_history_exists =
            table_exists(db_, "queue_terminal_job_history");
        exec(db_,
             "CREATE TABLE IF NOT EXISTS queue_latest_terminal_jobs ("
             "display_input_path TEXT PRIMARY KEY,"
             "job_id INTEGER NOT NULL UNIQUE"
             ");");
        exec(db_,
             "CREATE TABLE IF NOT EXISTS queue_terminal_job_history ("
             "display_input_path TEXT NOT NULL,"
             "job_id INTEGER PRIMARY KEY"
             ");");
        exec(db_,
             "CREATE INDEX IF NOT EXISTS idx_queue_jobs_machine_active "
             "ON queue_jobs(mode, status, id);");
        exec(db_,
             "CREATE INDEX IF NOT EXISTS idx_queue_terminal_history_key_id "
             "ON queue_terminal_job_history(display_input_path, job_id DESC);");
        exec(db_,
             "CREATE TRIGGER IF NOT EXISTS queue_latest_terminal_after_insert "
             "AFTER INSERT ON queue_jobs "
             "WHEN NEW.mode = 'whole' AND NEW.status NOT IN ('queued', 'running') "
             "BEGIN "
             "INSERT INTO queue_terminal_job_history(display_input_path, job_id) "
             "VALUES (CASE WHEN COALESCE(NEW.containment_policy, '') <> '' "
             "THEN COALESCE(NEW.logical_input_path, '') ELSE NEW.input_path END, NEW.id); "
             "INSERT INTO queue_latest_terminal_jobs(display_input_path, job_id) "
             "VALUES (CASE WHEN COALESCE(NEW.containment_policy, '') <> '' "
             "THEN COALESCE(NEW.logical_input_path, '') ELSE NEW.input_path END, NEW.id) "
             "ON CONFLICT(display_input_path) DO UPDATE SET job_id = excluded.job_id "
             "WHERE excluded.job_id > queue_latest_terminal_jobs.job_id; "
             "END;");
        exec(db_,
             "CREATE TRIGGER IF NOT EXISTS queue_latest_terminal_after_update "
             "AFTER UPDATE OF status, mode, input_path, containment_policy, logical_input_path "
             "ON queue_jobs "
             "BEGIN "
             "DELETE FROM queue_latest_terminal_jobs WHERE job_id = OLD.id; "
             "DELETE FROM queue_terminal_job_history WHERE job_id = OLD.id; "
             "INSERT INTO queue_terminal_job_history(display_input_path, job_id) "
             "SELECT CASE WHEN COALESCE(NEW.containment_policy, '') <> '' "
             "THEN COALESCE(NEW.logical_input_path, '') ELSE NEW.input_path END, NEW.id "
             "WHERE NEW.mode = 'whole' AND NEW.status NOT IN ('queued', 'running'); "
             "INSERT INTO queue_latest_terminal_jobs(display_input_path, job_id) "
             "SELECT CASE WHEN COALESCE(OLD.containment_policy, '') <> '' "
             "THEN COALESCE(OLD.logical_input_path, '') ELSE OLD.input_path END, job_id "
             "FROM queue_terminal_job_history "
             "WHERE display_input_path = ("
             "CASE WHEN COALESCE(OLD.containment_policy, '') <> '' "
             "THEN COALESCE(OLD.logical_input_path, '') ELSE OLD.input_path END) "
             "ORDER BY job_id DESC LIMIT 1 "
             "ON CONFLICT(display_input_path) DO UPDATE SET job_id = excluded.job_id "
             "; "
             "INSERT INTO queue_latest_terminal_jobs(display_input_path, job_id) "
             "SELECT display_input_path, job_id FROM queue_terminal_job_history "
             "WHERE display_input_path = ("
             "CASE WHEN COALESCE(NEW.containment_policy, '') <> '' "
             "THEN COALESCE(NEW.logical_input_path, '') ELSE NEW.input_path END) "
             "ORDER BY job_id DESC LIMIT 1 "
             "ON CONFLICT(display_input_path) DO UPDATE SET job_id = excluded.job_id "
             "; "
             "END;");
        exec(db_,
             "CREATE TRIGGER IF NOT EXISTS queue_latest_terminal_after_delete "
             "AFTER DELETE ON queue_jobs "
             "BEGIN "
             "DELETE FROM queue_latest_terminal_jobs WHERE job_id = OLD.id; "
             "DELETE FROM queue_terminal_job_history WHERE job_id = OLD.id; "
             "INSERT INTO queue_latest_terminal_jobs(display_input_path, job_id) "
             "SELECT CASE WHEN COALESCE(OLD.containment_policy, '') <> '' "
             "THEN COALESCE(OLD.logical_input_path, '') ELSE OLD.input_path END, job_id "
             "FROM queue_terminal_job_history "
             "WHERE display_input_path = ("
             "CASE WHEN COALESCE(OLD.containment_policy, '') <> '' "
             "THEN COALESCE(OLD.logical_input_path, '') ELSE OLD.input_path END) "
             "ORDER BY job_id DESC LIMIT 1 "
             "ON CONFLICT(display_input_path) DO UPDATE SET job_id = excluded.job_id "
             "; "
             "END;");
        if (!terminal_history_exists) {
            exec(db_,
                 "INSERT INTO queue_terminal_job_history(display_input_path, job_id) "
                 "SELECT CASE WHEN COALESCE(containment_policy, '') <> '' "
                 "THEN COALESCE(logical_input_path, '') ELSE input_path END, id "
                 "FROM queue_jobs "
                 "WHERE mode = 'whole' AND status NOT IN ('queued', 'running');");
        }
        if (!projection_exists || !terminal_history_exists) {
            exec(db_, "DELETE FROM queue_latest_terminal_jobs;");
            exec(db_,
                 "INSERT INTO queue_latest_terminal_jobs(display_input_path, job_id) "
                 "SELECT display_input_path, MAX(job_id) "
                 "FROM queue_terminal_job_history GROUP BY display_input_path;");
        }
        exec(db_, "COMMIT;");
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
    exec(db_,
         "CREATE TABLE IF NOT EXISTS queue_tasks ("
         "id INTEGER PRIMARY KEY AUTOINCREMENT,"
         "job_id INTEGER NOT NULL REFERENCES queue_jobs(id) ON DELETE CASCADE,"
         "stage TEXT NOT NULL,"
         "status TEXT NOT NULL,"
         "worker_id TEXT,"
         "attempt INTEGER NOT NULL DEFAULT 0,"
         "available_at_ms INTEGER NOT NULL,"
         "leased_until_ms INTEGER NOT NULL DEFAULT 0,"
         "lease_generation INTEGER NOT NULL DEFAULT 0,"
         "error TEXT,"
         "created_at_ms INTEGER NOT NULL,"
         "updated_at_ms INTEGER NOT NULL"
         ");");
    bool has_lease_generation = false;
    {
        Statement table_info(db_, "PRAGMA table_info(queue_tasks);");
        while (true) {
            const int result = sqlite3_step(table_info.get());
            if (result == SQLITE_DONE) {
                break;
            }
            if (result != SQLITE_ROW) {
                throw std::runtime_error("sqlite queue_tasks schema lookup failed: " +
                                         std::string(sqlite3_errmsg(db_)));
            }
            if (column_text_or_empty(table_info.get(), 1) == "lease_generation") {
                has_lease_generation = true;
                break;
            }
        }
    }
    if (!has_lease_generation) {
        exec(db_,
             "ALTER TABLE queue_tasks ADD COLUMN lease_generation "
             "INTEGER NOT NULL DEFAULT 0;");
    }
    exec(db_,
         "CREATE INDEX IF NOT EXISTS idx_queue_jobs_active_input "
         "ON queue_jobs(input_path, workspace_root, status);");
    exec(db_,
         "CREATE INDEX IF NOT EXISTS idx_queue_tasks_ready "
         "ON queue_tasks(status, available_at_ms, leased_until_ms, stage);");
    exec(db_,
         "CREATE INDEX IF NOT EXISTS idx_queue_tasks_job_id_id "
         "ON queue_tasks(job_id, id);");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS queue_workers ("
         "worker_id TEXT PRIMARY KEY,"
         "stages TEXT NOT NULL,"
         "heartbeat_at_ms INTEGER NOT NULL"
         ");");
    exec(db_,
         "CREATE INDEX IF NOT EXISTS idx_queue_workers_heartbeat "
         "ON queue_workers(heartbeat_at_ms);");
}

QueueJob QueueDb::enqueue_job(const QueueJobSpec& spec) {
    const std::string initial_stage = initial_stage_for_mode(spec.mode);

    exec(db_, "BEGIN IMMEDIATE;");
    try {
        if (const std::optional<QueueJob> existing = find_active_job(db_, spec)) {
            if (spec.containment.enabled() &&
                !strict_duplicate_is_compatible(*existing, spec)) {
                throw std::runtime_error(
                    "containment:job_contract_conflict: active queue job has an "
                    "incompatible mode or containment contract");
            }
            exec(db_, "COMMIT;");
            return *existing;
        }

        const std::int64_t now = epoch_ms_now();
        Statement insert_job(
            db_,
            "INSERT INTO queue_jobs (input_path, workspace_root, mode, status, options_json, "
            "containment_policy, logical_input_path, permitted_library_root, "
            "permitted_library_root_device, permitted_library_root_inode, input_device, "
            "input_inode, created_at_ms, updated_at_ms) "
            "VALUES (?, ?, ?, 'queued', ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
        bind_text(insert_job.get(), 1, spec.input_path);
        bind_text(insert_job.get(), 2, spec.workspace_root);
        bind_text(insert_job.get(), 3, spec.mode);
        bind_text(insert_job.get(), 4, spec.options_json);
        bind_nullable_text(insert_job.get(), 5, spec.containment.policy);
        bind_nullable_text(insert_job.get(), 6, spec.containment.logical_input_path);
        bind_nullable_text(insert_job.get(), 7, spec.containment.permitted_library_root);
        bind_nullable_text(
            insert_job.get(), 8, spec.containment.permitted_library_root_device);
        bind_nullable_text(
            insert_job.get(), 9, spec.containment.permitted_library_root_inode);
        bind_nullable_text(insert_job.get(), 10, spec.containment.input_device);
        bind_nullable_text(insert_job.get(), 11, spec.containment.input_inode);
        bind_int64(insert_job.get(), 12, now);
        bind_int64(insert_job.get(), 13, now);
        step_done(db_, insert_job.get());

        const std::int64_t job_id = sqlite3_last_insert_rowid(db_);
        Statement insert_task(
            db_,
            "INSERT INTO queue_tasks (job_id, stage, status, available_at_ms, leased_until_ms, "
            "created_at_ms, updated_at_ms) "
            "VALUES (?, ?, 'queued', ?, 0, ?, ?);");
        bind_int64(insert_task.get(), 1, job_id);
        bind_text(insert_task.get(), 2, initial_stage);
        bind_int64(insert_task.get(), 3, now);
        bind_int64(insert_task.get(), 4, now);
        bind_int64(insert_task.get(), 5, now);
        step_done(db_, insert_task.get());

        QueueJob job = find_job_by_id(db_, job_id);
        exec(db_, "COMMIT;");
        return job;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

std::optional<QueueJob> QueueDb::job(std::int64_t job_id) const {
    Statement statement(
        db_,
        "SELECT id, input_path, workspace_root, mode, status, options_json, "
        "COALESCE(disposition, ''), COALESCE(containment_policy, ''), "
        "COALESCE(logical_input_path, ''), COALESCE(permitted_library_root, ''), "
        "COALESCE(permitted_library_root_device, ''), "
        "COALESCE(permitted_library_root_inode, ''), COALESCE(input_device, ''), "
        "COALESCE(input_inode, '') "
        "FROM queue_jobs WHERE id = ?;");
    bind_int64(statement.get(), 1, job_id);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        return read_job(statement.get());
    }
    if (result == SQLITE_DONE) {
        return std::nullopt;
    }
    throw std::runtime_error("sqlite job lookup failed: " + std::string(sqlite3_errmsg(db_)));
}

std::vector<QueueJob> QueueDb::jobs() const {
    Statement statement(
        db_,
        "SELECT id, input_path, workspace_root, mode, status, options_json, "
        "COALESCE(disposition, ''), COALESCE(containment_policy, ''), "
        "COALESCE(logical_input_path, ''), COALESCE(permitted_library_root, ''), "
        "COALESCE(permitted_library_root_device, ''), "
        "COALESCE(permitted_library_root_inode, ''), COALESCE(input_device, ''), "
        "COALESCE(input_inode, '') "
        "FROM queue_jobs ORDER BY id ASC;");

    std::vector<QueueJob> out;
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return out;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error("sqlite jobs lookup failed: " + std::string(sqlite3_errmsg(db_)));
        }
        out.push_back(read_job(statement.get()));
    }
}

std::vector<QueueTask> QueueDb::tasks_for_job(std::int64_t job_id) const {
    Statement statement(
        db_,
        "SELECT id, job_id, stage, status, worker_id, attempt, available_at_ms, "
        "leased_until_ms, error, lease_generation "
        "FROM queue_tasks WHERE job_id = ? ORDER BY id ASC;");
    bind_int64(statement.get(), 1, job_id);

    std::vector<QueueTask> out;
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return out;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error("sqlite tasks lookup failed: " + std::string(sqlite3_errmsg(db_)));
        }
        out.push_back(read_task(statement.get()));
    }
}

QueueStatusPage QueueDb::web_status_page(
    std::size_t page_size,
    std::optional<QueueStatusCursor> cursor) const {
    if (page_size == 0 || page_size > 100) {
        throw std::invalid_argument("queue status page size must be between 1 and 100");
    }

    QueueStatusCursor position;
    if (cursor.has_value()) {
        position = *cursor;
        if (position.snapshot_max_job_id < 0 || position.after_job_id < 0 ||
            position.after_job_id > position.snapshot_max_job_id) {
            throw std::invalid_argument("invalid queue status cursor position");
        }
    } else {
        Statement maximum(db_, "SELECT COALESCE(MAX(id), 0) FROM queue_jobs;");
        const int result = sqlite3_step(maximum.get());
        if (result != SQLITE_ROW) {
            throw std::runtime_error(
                "sqlite queue status maximum lookup failed: " +
                std::string(sqlite3_errmsg(db_)));
        }
        position.snapshot_max_job_id = sqlite3_column_int64(maximum.get(), 0);
    }

    Statement statement(
        db_,
        "WITH relevant_ids(id) AS ("
        "SELECT id FROM queue_jobs INDEXED BY idx_queue_jobs_machine_active "
        "WHERE mode = 'whole' AND status IN ('queued', 'running') AND id <= ? "
        "UNION "
        "SELECT job_id FROM queue_latest_terminal_jobs WHERE job_id <= ? "
        "UNION "
        "SELECT ("
        "SELECT historic.job_id FROM queue_terminal_job_history AS historic "
        "INDEXED BY idx_queue_terminal_history_key_id "
        "WHERE historic.display_input_path = latest.display_input_path "
        "AND historic.job_id <= ? "
        "ORDER BY historic.job_id DESC LIMIT 1"
        ") FROM queue_latest_terminal_jobs AS latest WHERE latest.job_id > ?"
        "), page_ids(id) AS ("
        "SELECT id FROM relevant_ids WHERE id > ? ORDER BY id ASC LIMIT ?"
        ") "
        "SELECT jobs.id, jobs.input_path, jobs.workspace_root, jobs.mode, jobs.status, "
        "jobs.options_json, COALESCE(jobs.disposition, ''), "
        "COALESCE(jobs.containment_policy, ''), "
        "COALESCE(jobs.logical_input_path, ''), "
        "COALESCE(jobs.permitted_library_root, ''), "
        "COALESCE(jobs.permitted_library_root_device, ''), "
        "COALESCE(jobs.permitted_library_root_inode, ''), "
        "COALESCE(jobs.input_device, ''), COALESCE(jobs.input_inode, ''), "
        "tasks.id, tasks.job_id, tasks.stage, tasks.status, tasks.worker_id, "
        "tasks.attempt, tasks.available_at_ms, tasks.leased_until_ms, tasks.error, "
        "tasks.lease_generation "
        "FROM page_ids "
        "JOIN queue_jobs AS jobs ON jobs.id = page_ids.id "
        "LEFT JOIN queue_tasks AS tasks ON tasks.job_id = jobs.id "
        "ORDER BY jobs.id ASC, tasks.id ASC;");
    bind_int64(statement.get(), 1, position.snapshot_max_job_id);
    bind_int64(statement.get(), 2, position.snapshot_max_job_id);
    bind_int64(statement.get(), 3, position.snapshot_max_job_id);
    bind_int64(statement.get(), 4, position.snapshot_max_job_id);
    bind_int64(statement.get(), 5, position.after_job_id);
    bind_int64(statement.get(), 6, static_cast<std::int64_t>(page_size + 1));

    QueueStatusPage page;
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) break;
        if (result != SQLITE_ROW) {
            throw std::runtime_error(
                "sqlite queue status page lookup failed: " +
                std::string(sqlite3_errmsg(db_)));
        }

        const std::int64_t job_id = sqlite3_column_int64(statement.get(), 0);
        if (page.entries.empty() || page.entries.back().job.id != job_id) {
            page.entries.push_back(QueueStatusEntry{read_job(statement.get()), {}});
        }
        if (sqlite3_column_type(statement.get(), 14) != SQLITE_NULL) {
            page.entries.back().tasks.push_back(read_task(statement.get(), 14));
        }
    }

    if (page.entries.size() > page_size) {
        page.entries.resize(page_size);
        page.next_cursor = QueueStatusCursor{
            position.snapshot_max_job_id,
            page.entries.back().job.id,
        };
    }
    return page;
}

std::optional<QueueTask> QueueDb::lease_next_task(const std::string& worker_id,
                                                  const std::vector<std::string>& stages,
                                                  std::int64_t lease_ms) {
    if (stages.empty()) {
        return std::nullopt;
    }

    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const std::int64_t now = epoch_ms_now();
        Statement select(
            db_,
            "SELECT id, job_id, stage, status, worker_id, attempt, available_at_ms, "
            "leased_until_ms, error, lease_generation "
            "FROM queue_tasks "
            "WHERE available_at_ms <= ? "
            "AND (status = 'queued' OR (status = 'running' AND leased_until_ms < ?)) "
            "ORDER BY available_at_ms ASC, id ASC;");
        bind_int64(select.get(), 1, now);
        bind_int64(select.get(), 2, now);

        std::optional<QueueTask> chosen;
        while (true) {
            const int result = sqlite3_step(select.get());
            if (result == SQLITE_DONE) {
                break;
            }
            if (result != SQLITE_ROW) {
                throw std::runtime_error("sqlite task lease lookup failed: " +
                                         std::string(sqlite3_errmsg(db_)));
            }
            QueueTask task = read_task(select.get());
            if (contains_stage(stages, task.stage)) {
                chosen = task;
                break;
            }
        }

        if (!chosen.has_value()) {
            exec(db_, "COMMIT;");
            return std::nullopt;
        }

        const std::int64_t leased_until = now + lease_ms;
        Statement update_task(
            db_,
            "UPDATE queue_tasks SET status = 'running', worker_id = ?, leased_until_ms = ?, "
            "lease_generation = lease_generation + 1, updated_at_ms = ? WHERE id = ?;");
        bind_text(update_task.get(), 1, worker_id);
        bind_int64(update_task.get(), 2, leased_until);
        bind_int64(update_task.get(), 3, now);
        bind_int64(update_task.get(), 4, chosen->id);
        step_done(db_, update_task.get());

        Statement update_job(
            db_,
            "UPDATE queue_jobs SET status = 'running', updated_at_ms = ? WHERE id = ?;");
        bind_int64(update_job.get(), 1, now);
        bind_int64(update_job.get(), 2, chosen->job_id);
        step_done(db_, update_job.get());

        QueueTask leased = find_task_by_id(db_, chosen->id);
        exec(db_, "COMMIT;");
        return leased;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

bool QueueDb::renew_task_lease(std::int64_t task_id,
                               const std::string& worker_id,
                               std::int64_t lease_generation,
                               std::int64_t lease_ms) {
    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const std::int64_t now = epoch_ms_now();
        Statement update_task(
            db_,
            "UPDATE queue_tasks SET leased_until_ms = ?, updated_at_ms = ? "
            "WHERE id = ? AND status = 'running' AND worker_id = ? "
            "AND lease_generation = ?;");
        bind_int64(update_task.get(), 1, now + lease_ms);
        bind_int64(update_task.get(), 2, now);
        bind_int64(update_task.get(), 3, task_id);
        bind_text(update_task.get(), 4, worker_id);
        bind_int64(update_task.get(), 5, lease_generation);
        step_done(db_, update_task.get());
        const bool renewed = sqlite3_changes(db_) == 1;
        exec(db_, "COMMIT;");
        return renewed;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

bool QueueDb::complete_task(std::int64_t task_id,
                            const std::string& worker_id,
                            std::int64_t lease_generation) {
    return finalize_task_transaction(
        db_,
        task_id,
        worker_id,
        lease_generation,
        false,
        [] { return std::optional<std::string>{}; });
}

bool QueueDb::skip_task(std::int64_t task_id,
                        const std::string& worker_id,
                        std::int64_t lease_generation,
                        const std::string& disposition) {
    return finalize_task_transaction(
        db_,
        task_id,
        worker_id,
        lease_generation,
        false,
        [&disposition] { return std::optional<std::string>(disposition); });
}

bool QueueDb::fail_task(std::int64_t task_id,
                        const std::string& worker_id,
                        std::int64_t lease_generation,
                        const std::string& error,
                        std::int64_t max_attempts,
                        std::int64_t retry_delay_ms) {
    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const std::int64_t now = epoch_ms_now();
        QueueTask task = find_task_by_id(db_, task_id);
        if (task.status != "running" || task.worker_id != worker_id ||
            task.lease_generation != lease_generation) {
            exec(db_, "COMMIT;");
            return false;
        }
        const std::int64_t next_attempt = task.attempt + 1;
        if (next_attempt < max_attempts) {
            Statement retry_task(
                db_,
                "UPDATE queue_tasks SET status = 'queued', worker_id = NULL, attempt = ?, "
                "available_at_ms = ?, leased_until_ms = 0, error = ?, updated_at_ms = ? "
                "WHERE id = ? AND status = 'running' AND worker_id = ? "
                "AND lease_generation = ?;");
            bind_int64(retry_task.get(), 1, next_attempt);
            bind_int64(retry_task.get(), 2, now + retry_delay_ms);
            bind_text(retry_task.get(), 3, error);
            bind_int64(retry_task.get(), 4, now);
            bind_int64(retry_task.get(), 5, task_id);
            bind_text(retry_task.get(), 6, worker_id);
            bind_int64(retry_task.get(), 7, lease_generation);
            step_done(db_, retry_task.get());
            if (sqlite3_changes(db_) != 1) {
                exec(db_, "COMMIT;");
                return false;
            }

            Statement update_job(
                db_,
                "UPDATE queue_jobs SET status = 'queued', updated_at_ms = ? WHERE id = ?;");
            bind_int64(update_job.get(), 1, now);
            bind_int64(update_job.get(), 2, task.job_id);
            step_done(db_, update_job.get());
        } else {
            Statement fail_task(
                db_,
                "UPDATE queue_tasks SET status = 'failed', worker_id = NULL, attempt = ?, "
                "leased_until_ms = 0, error = ?, updated_at_ms = ? "
                "WHERE id = ? AND status = 'running' AND worker_id = ? "
                "AND lease_generation = ?;");
            bind_int64(fail_task.get(), 1, next_attempt);
            bind_text(fail_task.get(), 2, error);
            bind_int64(fail_task.get(), 3, now);
            bind_int64(fail_task.get(), 4, task_id);
            bind_text(fail_task.get(), 5, worker_id);
            bind_int64(fail_task.get(), 6, lease_generation);
            step_done(db_, fail_task.get());
            if (sqlite3_changes(db_) != 1) {
                exec(db_, "COMMIT;");
                return false;
            }

            Statement fail_job(
                db_,
                "UPDATE queue_jobs SET status = 'failed', updated_at_ms = ?, "
                "finished_at_ms = ? WHERE id = ?;");
            bind_int64(fail_job.get(), 1, now);
            bind_int64(fail_job.get(), 2, now);
            bind_int64(fail_job.get(), 3, task.job_id);
            step_done(db_, fail_job.get());
        }

        exec(db_, "COMMIT;");
        return true;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

bool QueueDb::with_task_ownership(std::int64_t task_id,
                                  const std::string& worker_id,
                                  std::int64_t lease_generation,
                                  const std::function<void()>& action) {
    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const QueueTask task = find_task_by_id(db_, task_id);
        if (task.status != "running" || task.worker_id != worker_id ||
            task.lease_generation != lease_generation ||
            task.leased_until_ms < epoch_ms_now()) {
            exec(db_, "COMMIT;");
            return false;
        }

        action();
        exec(db_, "COMMIT;");
        return true;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

bool QueueDb::finalize_task_with_ownership(
    std::int64_t task_id,
    const std::string& worker_id,
    std::int64_t lease_generation,
    const std::function<std::optional<std::string>()>& action) {
    return finalize_task_transaction(
        db_,
        task_id,
        worker_id,
        lease_generation,
        true,
        action);
}

std::size_t QueueDb::release_tasks_for_worker(const std::string& worker_id) {
    exec(db_, "BEGIN IMMEDIATE;");
    try {
        const std::int64_t now = epoch_ms_now();
        Statement update_jobs(
            db_,
            "UPDATE queue_jobs SET status = 'queued', updated_at_ms = ? "
            "WHERE id IN ("
            "SELECT DISTINCT job_id FROM queue_tasks "
            "WHERE status = 'running' AND worker_id = ?"
            ");");
        bind_int64(update_jobs.get(), 1, now);
        bind_text(update_jobs.get(), 2, worker_id);
        step_done(db_, update_jobs.get());

        Statement update_tasks(
            db_,
            "UPDATE queue_tasks SET status = 'queued', worker_id = NULL, leased_until_ms = 0, "
            "updated_at_ms = ? WHERE status = 'running' AND worker_id = ?;");
        bind_int64(update_tasks.get(), 1, now);
        bind_text(update_tasks.get(), 2, worker_id);
        step_done(db_, update_tasks.get());
        const std::size_t released = static_cast<std::size_t>(sqlite3_changes(db_));

        exec(db_, "COMMIT;");
        return released;
    } catch (...) {
        exec(db_, "ROLLBACK;");
        throw;
    }
}

bool QueueDb::has_incomplete_tasks_for_stages(const std::vector<std::string>& stages) const {
    if (stages.empty()) {
        return false;
    }

    Statement statement(
        db_,
        "SELECT stage FROM queue_tasks WHERE status IN ('queued', 'running');");
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return false;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error("sqlite incomplete task lookup failed: " +
                                     std::string(sqlite3_errmsg(db_)));
        }
        if (contains_stage(stages, column_text_or_empty(statement.get(), 0))) {
            return true;
        }
    }
}

void QueueDb::record_worker_heartbeat(const std::string& worker_id,
                                      const std::vector<std::string>& stages) {
    const std::int64_t now = epoch_ms_now();
    Statement statement(
        db_,
        "INSERT INTO queue_workers (worker_id, stages, heartbeat_at_ms) "
        "VALUES (?, ?, ?) "
        "ON CONFLICT(worker_id) DO UPDATE SET "
        "stages = excluded.stages, heartbeat_at_ms = excluded.heartbeat_at_ms;");
    bind_text(statement.get(), 1, worker_id);
    bind_text(statement.get(), 2, join_stages(stages));
    bind_int64(statement.get(), 3, now);
    step_done(db_, statement.get());
}

std::vector<QueueWorker> QueueDb::active_workers(std::int64_t active_within_ms) const {
    const std::int64_t now = epoch_ms_now();
    const std::int64_t threshold = now - std::max<std::int64_t>(0, active_within_ms);
    Statement statement(
        db_,
        "SELECT worker_id, stages, heartbeat_at_ms "
        "FROM queue_workers WHERE heartbeat_at_ms >= ? ORDER BY worker_id ASC;");
    bind_int64(statement.get(), 1, threshold);

    std::vector<QueueWorker> out;
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return out;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error("sqlite worker lookup failed: " +
                                     std::string(sqlite3_errmsg(db_)));
        }
        out.push_back(read_worker(statement.get()));
    }
}

QueueDb::QueueDb(sqlite3* db) : db_(db) {}

}  // namespace vt
