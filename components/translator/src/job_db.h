#pragma once

#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace vt {

enum class StageStatus {
    Planned,
    Running,
    Succeeded,
    Failed,
    Partial,
};

const char* stage_status_to_string(StageStatus status);
StageStatus stage_status_from_string(const std::string& value);

struct ArtifactRecord {
    std::string name;
    std::string path;
    std::string content_hash;
};

struct PerformanceEvent {
    std::string kind;
    std::string name;
    std::string status;
    std::int64_t started_at_ms = 0;
    std::optional<std::int64_t> duration_ms;
    std::string provider;
    std::string model;
    std::string segment_id;
    std::optional<std::int64_t> item_count;
    std::optional<std::int64_t> prompt_tokens;
    std::optional<std::int64_t> completion_tokens;
    std::optional<std::int64_t> total_tokens;
    std::optional<double> tokens_per_second;
    std::string token_source;
    std::string error;
};

class JobDb {
public:
    static JobDb open(const std::filesystem::path& path);

    JobDb(const JobDb&) = delete;
    JobDb& operator=(const JobDb&) = delete;
    JobDb(JobDb&& other) noexcept;
    JobDb& operator=(JobDb&& other) noexcept;
    ~JobDb();

    void initialize();
    void upsert_job(const std::string& input_path, const std::string& content_hash);
    void set_stage_status(const std::string& stage_name, StageStatus status);
    StageStatus stage_status(const std::string& stage_name) const;
    void record_artifact(const std::string& name,
                         const std::string& path,
                         const std::string& content_hash);
    std::optional<ArtifactRecord> artifact(const std::string& name) const;
    void record_performance_event(const PerformanceEvent& event);
    std::vector<PerformanceEvent> performance_events() const;

private:
    explicit JobDb(sqlite3* db);

    sqlite3* db_;
};

}  // namespace vt
