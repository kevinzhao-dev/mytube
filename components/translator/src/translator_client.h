#pragma once

#include "adapters.h"
#include "jsonl_segments.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vt {

struct TranslatorMetric {
    std::string status;
    std::int64_t started_at_ms = 0;
    std::optional<std::int64_t> duration_ms;
    std::string provider;
    std::string model;
    std::string segment_id;
    std::optional<std::int64_t> prompt_tokens;
    std::optional<std::int64_t> completion_tokens;
    std::optional<std::int64_t> total_tokens;
    std::optional<double> tokens_per_second;
    std::string token_source;
    std::string error;
};

using TranslatorMetricCallback = std::function<void(const TranslatorMetric&)>;

struct TranslatorConfig {
    std::filesystem::path curl_executable = "/usr/bin/curl";
    TranslatorEndpoint endpoint = plan_ollama_translator("qwen3.8:27b");
    std::filesystem::path request_dir;
    int max_tokens = 96;
    TranslatorMetricCallback metrics_callback;
    CancellationCheck cancellation_requested;
};

std::vector<JsonlSegment> translate_segments_openai_compatible(
    const std::vector<JsonlSegment>& input,
    const TranslatorConfig& config,
    const std::filesystem::path& output_jsonl);

}  // namespace vt
