#include "job_db.h"

#include <sqlite3.h>

#include <filesystem>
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

void bind_optional_int64(sqlite3_stmt* statement,
                         int index,
                         const std::optional<std::int64_t>& value) {
    if (!value.has_value()) {
        if (sqlite3_bind_null(statement, index) != SQLITE_OK) {
            throw std::runtime_error("sqlite bind null failed");
        }
        return;
    }
    bind_int64(statement, index, *value);
}

void bind_optional_double(sqlite3_stmt* statement,
                          int index,
                          const std::optional<double>& value) {
    if (!value.has_value()) {
        if (sqlite3_bind_null(statement, index) != SQLITE_OK) {
            throw std::runtime_error("sqlite bind null failed");
        }
        return;
    }
    if (sqlite3_bind_double(statement, index, *value) != SQLITE_OK) {
        throw std::runtime_error("sqlite bind double failed");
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

std::optional<std::int64_t> column_optional_int64(sqlite3_stmt* statement, int index) {
    if (sqlite3_column_type(statement, index) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_int64(statement, index);
}

std::optional<double> column_optional_double(sqlite3_stmt* statement, int index) {
    if (sqlite3_column_type(statement, index) == SQLITE_NULL) {
        return std::nullopt;
    }
    return sqlite3_column_double(statement, index);
}

}  // namespace

const char* stage_status_to_string(StageStatus status) {
    switch (status) {
        case StageStatus::Planned:
            return "planned";
        case StageStatus::Running:
            return "running";
        case StageStatus::Succeeded:
            return "succeeded";
        case StageStatus::Failed:
            return "failed";
        case StageStatus::Partial:
            return "partial";
    }
    throw std::invalid_argument("unknown stage status");
}

StageStatus stage_status_from_string(const std::string& value) {
    if (value == "planned") {
        return StageStatus::Planned;
    }
    if (value == "running") {
        return StageStatus::Running;
    }
    if (value == "succeeded") {
        return StageStatus::Succeeded;
    }
    if (value == "failed") {
        return StageStatus::Failed;
    }
    if (value == "partial") {
        return StageStatus::Partial;
    }
    throw std::invalid_argument("invalid stage status: " + value);
}

JobDb JobDb::open(const std::filesystem::path& path) {
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    sqlite3* db = nullptr;
    if (sqlite3_open(path.string().c_str(), &db) != SQLITE_OK) {
        std::string message = db ? sqlite3_errmsg(db) : "unknown sqlite open error";
        sqlite3_close(db);
        throw std::runtime_error("cannot open job database: " + message);
    }

    return JobDb(db);
}

JobDb::JobDb(JobDb&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}

JobDb& JobDb::operator=(JobDb&& other) noexcept {
    if (this != &other) {
        sqlite3_close(db_);
        db_ = std::exchange(other.db_, nullptr);
    }
    return *this;
}

JobDb::~JobDb() {
    sqlite3_close(db_);
}

void JobDb::initialize() {
    exec(db_, "PRAGMA foreign_keys = ON;");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS job ("
         "id INTEGER PRIMARY KEY CHECK (id = 1),"
         "input_path TEXT NOT NULL,"
         "content_hash TEXT NOT NULL,"
         "updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP"
         ");");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS stages ("
         "name TEXT PRIMARY KEY,"
         "status TEXT NOT NULL,"
         "updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP"
         ");");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS artifacts ("
         "name TEXT PRIMARY KEY,"
         "path TEXT NOT NULL,"
         "content_hash TEXT NOT NULL,"
         "updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP"
         ");");
    exec(db_,
         "CREATE TABLE IF NOT EXISTS performance_events ("
         "id INTEGER PRIMARY KEY AUTOINCREMENT,"
         "kind TEXT NOT NULL,"
         "name TEXT NOT NULL,"
         "status TEXT NOT NULL,"
         "started_at_ms INTEGER NOT NULL,"
         "duration_ms INTEGER,"
         "provider TEXT,"
         "model TEXT,"
         "segment_id TEXT,"
         "item_count INTEGER,"
         "prompt_tokens INTEGER,"
         "completion_tokens INTEGER,"
         "total_tokens INTEGER,"
         "tokens_per_second REAL,"
         "token_source TEXT,"
         "error TEXT,"
         "created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP"
         ");");
}

void JobDb::upsert_job(const std::string& input_path, const std::string& content_hash) {
    Statement statement(
        db_,
        "INSERT INTO job (id, input_path, content_hash, updated_at) "
        "VALUES (1, ?, ?, CURRENT_TIMESTAMP) "
        "ON CONFLICT(id) DO UPDATE SET "
        "input_path = excluded.input_path, "
        "content_hash = excluded.content_hash, "
        "updated_at = CURRENT_TIMESTAMP;");
    bind_text(statement.get(), 1, input_path);
    bind_text(statement.get(), 2, content_hash);
    step_done(db_, statement.get());
}

void JobDb::set_stage_status(const std::string& stage_name, StageStatus status) {
    Statement statement(
        db_,
        "INSERT INTO stages (name, status, updated_at) "
        "VALUES (?, ?, CURRENT_TIMESTAMP) "
        "ON CONFLICT(name) DO UPDATE SET "
        "status = excluded.status, "
        "updated_at = CURRENT_TIMESTAMP;");
    bind_text(statement.get(), 1, stage_name);
    bind_text(statement.get(), 2, stage_status_to_string(status));
    step_done(db_, statement.get());
}

StageStatus JobDb::stage_status(const std::string& stage_name) const {
    Statement statement(db_, "SELECT status FROM stages WHERE name = ?;");
    bind_text(statement.get(), 1, stage_name);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(statement.get(), 0);
        return stage_status_from_string(reinterpret_cast<const char*>(text));
    }
    if (result == SQLITE_DONE) {
        return StageStatus::Planned;
    }
    throw std::runtime_error("sqlite stage lookup failed: " + std::string(sqlite3_errmsg(db_)));
}

void JobDb::record_artifact(const std::string& name,
                            const std::string& path,
                            const std::string& content_hash) {
    Statement statement(
        db_,
        "INSERT INTO artifacts (name, path, content_hash, updated_at) "
        "VALUES (?, ?, ?, CURRENT_TIMESTAMP) "
        "ON CONFLICT(name) DO UPDATE SET "
        "path = excluded.path, "
        "content_hash = excluded.content_hash, "
        "updated_at = CURRENT_TIMESTAMP;");
    bind_text(statement.get(), 1, name);
    bind_text(statement.get(), 2, path);
    bind_text(statement.get(), 3, content_hash);
    step_done(db_, statement.get());
}

std::optional<ArtifactRecord> JobDb::artifact(const std::string& name) const {
    Statement statement(db_, "SELECT name, path, content_hash FROM artifacts WHERE name = ?;");
    bind_text(statement.get(), 1, name);

    const int result = sqlite3_step(statement.get());
    if (result == SQLITE_ROW) {
        ArtifactRecord record;
        record.name = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 0));
        record.path = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1));
        record.content_hash = reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 2));
        return record;
    }
    if (result == SQLITE_DONE) {
        return std::nullopt;
    }
    throw std::runtime_error("sqlite artifact lookup failed: " + std::string(sqlite3_errmsg(db_)));
}

void JobDb::record_performance_event(const PerformanceEvent& event) {
    Statement statement(
        db_,
        "INSERT INTO performance_events ("
        "kind, name, status, started_at_ms, duration_ms, provider, model, segment_id, "
        "item_count, prompt_tokens, completion_tokens, total_tokens, tokens_per_second, "
        "token_source, error"
        ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
    bind_text(statement.get(), 1, event.kind);
    bind_text(statement.get(), 2, event.name);
    bind_text(statement.get(), 3, event.status);
    bind_int64(statement.get(), 4, event.started_at_ms);
    bind_optional_int64(statement.get(), 5, event.duration_ms);
    bind_nullable_text(statement.get(), 6, event.provider);
    bind_nullable_text(statement.get(), 7, event.model);
    bind_nullable_text(statement.get(), 8, event.segment_id);
    bind_optional_int64(statement.get(), 9, event.item_count);
    bind_optional_int64(statement.get(), 10, event.prompt_tokens);
    bind_optional_int64(statement.get(), 11, event.completion_tokens);
    bind_optional_int64(statement.get(), 12, event.total_tokens);
    bind_optional_double(statement.get(), 13, event.tokens_per_second);
    bind_nullable_text(statement.get(), 14, event.token_source);
    bind_nullable_text(statement.get(), 15, event.error);
    step_done(db_, statement.get());
}

std::vector<PerformanceEvent> JobDb::performance_events() const {
    Statement statement(
        db_,
        "SELECT kind, name, status, started_at_ms, duration_ms, provider, model, segment_id, "
        "item_count, prompt_tokens, completion_tokens, total_tokens, tokens_per_second, "
        "token_source, error "
        "FROM performance_events ORDER BY id ASC;");

    std::vector<PerformanceEvent> events;
    while (true) {
        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return events;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error("sqlite performance event lookup failed: " +
                                     std::string(sqlite3_errmsg(db_)));
        }

        PerformanceEvent event;
        event.kind = column_text_or_empty(statement.get(), 0);
        event.name = column_text_or_empty(statement.get(), 1);
        event.status = column_text_or_empty(statement.get(), 2);
        event.started_at_ms = sqlite3_column_int64(statement.get(), 3);
        event.duration_ms = column_optional_int64(statement.get(), 4);
        event.provider = column_text_or_empty(statement.get(), 5);
        event.model = column_text_or_empty(statement.get(), 6);
        event.segment_id = column_text_or_empty(statement.get(), 7);
        event.item_count = column_optional_int64(statement.get(), 8);
        event.prompt_tokens = column_optional_int64(statement.get(), 9);
        event.completion_tokens = column_optional_int64(statement.get(), 10);
        event.total_tokens = column_optional_int64(statement.get(), 11);
        event.tokens_per_second = column_optional_double(statement.get(), 12);
        event.token_source = column_text_or_empty(statement.get(), 13);
        event.error = column_text_or_empty(statement.get(), 14);
        events.push_back(event);
    }
}

JobDb::JobDb(sqlite3* db) : db_(db) {}

}  // namespace vt
