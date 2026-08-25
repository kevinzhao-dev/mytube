#pragma once

#include "pipeline.h"
#include "queue_containment.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vt {

enum class CliCommand {
    Run,
    QueueSubmit,
    QueueStatus,
    QueueReleaseWorker,
    QueueWorker,
    QueueWorkers,
};

enum class TranslatorEndpointPolicy {
    Pinned,
    Managed,
};

struct CliParseResult {
    RunOptions options;
    CliCommand command = CliCommand::Run;
    bool show_help = false;
    std::string queue_mode = "stage";
    std::string worker_id = "worker";
    std::vector<std::string> worker_stages;
    bool worker_once = false;
    bool worker_drain = false;
    bool json_output = false;
    int queue_status_page_size = 100;
    std::optional<std::int64_t> queue_status_snapshot_max_job_id;
    std::optional<std::int64_t> queue_status_after_job_id;
    int worker_poll_ms = 1000;
    int worker_lease_ms = 300000;
    int worker_max_attempts = 2;
    int worker_active_within_ms = 30000;
    TranslatorEndpointPolicy translator_endpoint_policy =
        TranslatorEndpointPolicy::Pinned;
    std::optional<std::string> managed_translator_base_url;
    std::optional<std::string> managed_translator_model;
    QueueContainmentContract containment;
};

std::string usage_text();

CliParseResult parse_cli_args(const std::vector<std::string>& args);

}  // namespace vt
