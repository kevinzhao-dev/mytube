#pragma once

#include "queue_containment.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace vt {

struct QueueJobSpec {
    std::string input_path;
    std::string workspace_root;
    std::string mode = "stage";
    std::string options_json = "{}";
    QueueContainmentContract containment;
};

struct QueueJob {
    std::int64_t id = 0;
    std::string input_path;
    std::string workspace_root;
    std::string mode;
    std::string status;
    std::string options_json;
    std::string disposition;
    QueueContainmentContract containment;
};

struct QueueTask {
    std::int64_t id = 0;
    std::int64_t job_id = 0;
    std::string stage;
    std::string status;
    std::string worker_id;
    std::int64_t attempt = 0;
    std::int64_t available_at_ms = 0;
    std::int64_t leased_until_ms = 0;
    std::int64_t lease_generation = 0;
    std::string error;
};

struct QueueWorker {
    std::string worker_id;
    std::string stages;
    std::int64_t heartbeat_at_ms = 0;
};

struct QueueStatusCursor {
    std::int64_t snapshot_max_job_id = 0;
    std::int64_t after_job_id = 0;
};

struct QueueStatusEntry {
    QueueJob job;
    std::vector<QueueTask> tasks;
};

struct QueueStatusPage {
    std::vector<QueueStatusEntry> entries;
    std::optional<QueueStatusCursor> next_cursor;
};

class QueueDb {
public:
    static QueueDb open(const std::filesystem::path& path);

    QueueDb(const QueueDb&) = delete;
    QueueDb& operator=(const QueueDb&) = delete;
    QueueDb(QueueDb&& other) noexcept;
    QueueDb& operator=(QueueDb&& other) noexcept;
    ~QueueDb();

    void initialize();
    QueueJob enqueue_job(const QueueJobSpec& spec);
    std::optional<QueueJob> job(std::int64_t job_id) const;
    std::vector<QueueJob> jobs() const;
    std::vector<QueueTask> tasks_for_job(std::int64_t job_id) const;
    QueueStatusPage web_status_page(
        std::size_t page_size,
        std::optional<QueueStatusCursor> cursor = std::nullopt) const;
    std::optional<QueueTask> lease_next_task(const std::string& worker_id,
                                             const std::vector<std::string>& stages,
                                             std::int64_t lease_ms);
    bool renew_task_lease(std::int64_t task_id,
                          const std::string& worker_id,
                          std::int64_t lease_generation,
                          std::int64_t lease_ms);
    bool complete_task(std::int64_t task_id,
                       const std::string& worker_id,
                       std::int64_t lease_generation);
    bool skip_task(std::int64_t task_id,
                   const std::string& worker_id,
                   std::int64_t lease_generation,
                   const std::string& disposition);
    bool fail_task(std::int64_t task_id,
                   const std::string& worker_id,
                   std::int64_t lease_generation,
                   const std::string& error,
                   std::int64_t max_attempts,
                   std::int64_t retry_delay_ms);
    bool with_task_ownership(std::int64_t task_id,
                             const std::string& worker_id,
                             std::int64_t lease_generation,
                             const std::function<void()>& action);
    bool finalize_task_with_ownership(
        std::int64_t task_id,
        const std::string& worker_id,
        std::int64_t lease_generation,
        const std::function<std::optional<std::string>()>& action);
    std::size_t release_tasks_for_worker(const std::string& worker_id);
    bool has_incomplete_tasks_for_stages(const std::vector<std::string>& stages) const;
    void record_worker_heartbeat(const std::string& worker_id,
                                 const std::vector<std::string>& stages);
    std::vector<QueueWorker> active_workers(std::int64_t active_within_ms) const;

private:
    explicit QueueDb(sqlite3* db);

    sqlite3* db_;
};

}  // namespace vt
