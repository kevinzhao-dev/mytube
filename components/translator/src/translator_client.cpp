#include "translator_client.h"

#include "atomic_write.h"
#include "process_runner.h"
#include "utf8.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <sstream>
#include <stdexcept>

namespace vt {
namespace {

std::int64_t epoch_ms_now() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::int64_t elapsed_ms_since(std::chrono::steady_clock::time_point started) {
    const auto elapsed = std::chrono::steady_clock::now() - started;
    return std::max<std::int64_t>(
        1, std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

std::string escape_json_string(const std::string& value) {
    const std::string safe_value = replace_invalid_utf8(value);
    std::ostringstream out;
    for (unsigned char ch : safe_value) {
        switch (ch) {
            case '"':
                out << "\\\"";
                break;
            case '\\':
                out << "\\\\";
                break;
            case '\n':
                out << "\\n";
                break;
            case '\r':
                out << "\\r";
                break;
            case '\t':
                out << "\\t";
                break;
            default:
                out << static_cast<char>(ch);
                break;
        }
    }
    return out.str();
}

std::string decode_json_string_at(const std::string& body, std::size_t& index) {
    while (index < body.size() &&
           std::isspace(static_cast<unsigned char>(body[index])) != 0) {
        ++index;
    }
    if (index >= body.size() || body[index] != '"') {
        throw std::invalid_argument("expected JSON string");
    }
    ++index;

    std::string out;
    while (index < body.size()) {
        const char ch = body[index++];
        if (ch == '"') {
            return out;
        }
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (index >= body.size()) {
            throw std::invalid_argument("unterminated JSON escape");
        }
        const char escaped = body[index++];
        switch (escaped) {
            case '"':
            case '\\':
                out.push_back(escaped);
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            default:
                throw std::invalid_argument("unsupported JSON escape in translation response");
        }
    }
    throw std::invalid_argument("unterminated JSON string");
}

std::string translator_provider_name(TranslatorProvider provider) {
    switch (provider) {
        case TranslatorProvider::Ollama:
            return "ollama";
        case TranslatorProvider::LlamaCpp:
            return "llamacpp";
    }
    throw std::invalid_argument("unknown translator provider");
}

std::string endpoint_chat_completions_url(const TranslatorEndpoint& endpoint) {
    if (!endpoint.base_url.empty() && endpoint.base_url.back() == '/') {
        return endpoint.base_url + "chat/completions";
    }
    return endpoint.base_url + "/chat/completions";
}

std::string make_prompt(const JsonlSegment& segment) {
    return "你是專業日文到台灣繁體中文字幕譯者。"
           "請把下列日文翻成自然、精簡、符合台灣觀眾閱讀習慣的繁體中文。"
           "不要輸出解釋，只輸出翻譯文字。\n\n日文：\n" +
           segment.source_text;
}

std::string make_request_json(const std::string& prompt, const TranslatorConfig& config) {
    std::string request = "{"
                          "\"model\":\"" +
                          escape_json_string(config.endpoint.model) +
                          "\","
                          "\"temperature\":0,"
                          "\"max_tokens\":" +
                          std::to_string(config.max_tokens) + ",";
    if (config.endpoint.provider == TranslatorProvider::LlamaCpp) {
        request += "\"chat_template_kwargs\":{\"enable_thinking\":false},";
    }
    request += "\"messages\":["
               "{\"role\":\"user\",\"content\":\"" +
               escape_json_string(prompt) + "\"}"
               "]"
               "}";
    return request;
}

std::size_t find_matching_brace(const std::string& body, std::size_t open_index) {
    if (open_index >= body.size() || body[open_index] != '{') {
        throw std::invalid_argument("expected JSON object");
    }
    int depth = 0;
    bool in_string = false;
    bool escaping = false;
    for (std::size_t index = open_index; index < body.size(); ++index) {
        const char ch = body[index];
        if (in_string) {
            if (escaping) {
                escaping = false;
            } else if (ch == '\\') {
                escaping = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
            continue;
        }
        if (ch == '{') {
            ++depth;
        } else if (ch == '}') {
            --depth;
            if (depth == 0) {
                return index;
            }
        }
    }
    throw std::invalid_argument("unbalanced JSON object");
}

std::optional<std::int64_t> extract_integer_field(const std::string& body,
                                                  const std::string& field,
                                                  std::size_t start,
                                                  std::size_t end) {
    const std::string needle = "\"" + field + "\"";
    const std::size_t field_index = body.find(needle, start);
    if (field_index == std::string::npos || field_index >= end) {
        return std::nullopt;
    }
    const std::size_t colon = body.find(':', field_index + needle.size());
    if (colon == std::string::npos || colon >= end) {
        return std::nullopt;
    }
    std::size_t value = colon + 1;
    while (value < end && std::isspace(static_cast<unsigned char>(body[value])) != 0) {
        ++value;
    }
    if (value >= end || std::isdigit(static_cast<unsigned char>(body[value])) == 0) {
        return std::nullopt;
    }
    std::int64_t out = 0;
    while (value < end && std::isdigit(static_cast<unsigned char>(body[value])) != 0) {
        out = out * 10 + (body[value] - '0');
        ++value;
    }
    return out;
}

struct ResponseUsage {
    std::int64_t prompt_tokens = 0;
    std::int64_t completion_tokens = 0;
    std::int64_t total_tokens = 0;
};

std::optional<ResponseUsage> extract_response_usage(const std::string& body) {
    const std::string needle = "\"usage\"";
    const std::size_t field = body.find(needle);
    if (field == std::string::npos) {
        return std::nullopt;
    }
    const std::size_t colon = body.find(':', field + needle.size());
    if (colon == std::string::npos) {
        return std::nullopt;
    }
    std::size_t object_start = colon + 1;
    while (object_start < body.size() &&
           std::isspace(static_cast<unsigned char>(body[object_start])) != 0) {
        ++object_start;
    }
    if (object_start >= body.size() || body[object_start] != '{') {
        return std::nullopt;
    }
    std::size_t object_end = 0;
    try {
        object_end = find_matching_brace(body, object_start);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    const auto prompt = extract_integer_field(body, "prompt_tokens", object_start, object_end);
    const auto completion =
        extract_integer_field(body, "completion_tokens", object_start, object_end);
    const auto total = extract_integer_field(body, "total_tokens", object_start, object_end);
    if (!prompt.has_value() || !completion.has_value() || !total.has_value()) {
        return std::nullopt;
    }
    return ResponseUsage{*prompt, *completion, *total};
}

std::int64_t utf8_codepoint_count(const std::string& text) {
    std::int64_t count = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xc0) != 0x80) {
            ++count;
        }
    }
    return count;
}

std::int64_t estimate_tokens(const std::string& text) {
    return std::max<std::int64_t>(1, (utf8_codepoint_count(text) + 3) / 4);
}

void fill_usage_or_estimate(TranslatorMetric& metric,
                            const std::string& response_body,
                            const std::string& prompt,
                            const std::string& content) {
    const std::optional<ResponseUsage> usage = extract_response_usage(response_body);
    if (usage.has_value()) {
        metric.prompt_tokens = usage->prompt_tokens;
        metric.completion_tokens = usage->completion_tokens;
        metric.total_tokens = usage->total_tokens;
        metric.token_source = "usage";
    } else {
        metric.prompt_tokens = estimate_tokens(prompt);
        metric.completion_tokens = estimate_tokens(content);
        metric.total_tokens = *metric.prompt_tokens + *metric.completion_tokens;
        metric.token_source = "estimated";
    }

    if (metric.duration_ms.has_value() && *metric.duration_ms > 0 &&
        metric.completion_tokens.has_value()) {
        metric.tokens_per_second =
            static_cast<double>(*metric.completion_tokens) /
            (static_cast<double>(*metric.duration_ms) / 1000.0);
    }
}

void emit_metric(const TranslatorConfig& config, const TranslatorMetric& metric) {
    if (config.metrics_callback) {
        config.metrics_callback(metric);
    }
}

std::string extract_response_content(const std::string& body) {
    const std::string needle = "\"content\"";
    const std::size_t field = body.find(needle);
    if (field == std::string::npos) {
        throw std::invalid_argument("translation response missing content");
    }
    const std::size_t colon = body.find(':', field + needle.size());
    if (colon == std::string::npos) {
        throw std::invalid_argument("translation response content missing colon");
    }
    std::size_t value = colon + 1;
    return decode_json_string_at(body, value);
}

CommandSpec plan_curl_chat_completion(const std::filesystem::path& curl_executable,
                                      const TranslatorEndpoint& endpoint,
                                      const std::filesystem::path& request_json) {
    return CommandSpec{
        curl_executable.string(),
        {
            "-sS",
            "-X",
            "POST",
            endpoint_chat_completions_url(endpoint),
            "-H",
            "Content-Type: application/json",
            "--data-binary",
            "@" + request_json.string(),
        },
    };
}

}  // namespace

std::vector<JsonlSegment> translate_segments_openai_compatible(
    const std::vector<JsonlSegment>& input,
    const TranslatorConfig& config,
    const std::filesystem::path& output_jsonl) {
    std::filesystem::create_directories(config.request_dir);

    std::vector<JsonlSegment> translated = input;
    for (JsonlSegment& segment : translated) {
        const std::filesystem::path request_path =
            config.request_dir / (segment.id + ".request.json");
        // A deterministic empty completion otherwise poisons every whole-video retry.
        // Retry only this segment once with a clarification; never accept an empty
        // subtitle or substitute reasoning text for a translation.
        for (int request_attempt = 0; request_attempt < 2; ++request_attempt) {
            if (config.cancellation_requested && config.cancellation_requested()) {
                throw std::runtime_error("process cancelled");
            }
            const std::string prompt = make_prompt(segment) +
                (request_attempt == 0 ? "" :
                 "\n\n請務必輸出非空白的翻譯；人名或擬聲詞請保留，不要省略。");

            TranslatorMetric metric;
            metric.started_at_ms = epoch_ms_now();
            metric.provider = translator_provider_name(config.endpoint.provider);
            metric.model = config.endpoint.model;
            metric.segment_id = segment.id;
            bool metric_emitted = false;
            const auto started = std::chrono::steady_clock::now();

            try {
                atomic_write_text(request_path, make_request_json(prompt, config));

                CommandSpec command =
                    plan_curl_chat_completion(config.curl_executable, config.endpoint, request_path);
                ProcessResult process = run_process(command, config.cancellation_requested);
                metric.duration_ms = elapsed_ms_since(started);
                if (process.exit_code != 0) {
                    metric.status = "failed";
                    metric.token_source = "unavailable";
                    metric.error = "translation request failed with exit " +
                                   std::to_string(process.exit_code) + ": " + process.stderr_text;
                    emit_metric(config, metric);
                    metric_emitted = true;
                    throw std::runtime_error(metric.error);
                }

                segment.target_text = extract_response_content(process.stdout_text);
                if (segment.target_text.find_first_not_of(" \t\r\n") == std::string::npos) {
                    metric.status = "failed";
                    metric.token_source = "unavailable";
                    metric.error = "empty translation content for " + segment.id;
                    emit_metric(config, metric);
                    metric_emitted = true;
                    if (request_attempt == 0) {
                        continue;
                    }
                    throw std::runtime_error(metric.error);
                }

                metric.status = "succeeded";
                fill_usage_or_estimate(metric, process.stdout_text, prompt, segment.target_text);
                emit_metric(config, metric);
                metric_emitted = true;
            } catch (const std::exception& error) {
                if (!metric_emitted) {
                    metric.duration_ms = elapsed_ms_since(started);
                    metric.status = "failed";
                    metric.token_source = "unavailable";
                    metric.error = error.what();
                    emit_metric(config, metric);
                }
                throw;
            }
            segment.translator_backend =
                translator_provider_name(config.endpoint.provider) + ":" + config.endpoint.model;
            segment.attempt += 1;
            break;
        }
    }

    write_segments_jsonl(output_jsonl, translated);
    return translated;
}

}  // namespace vt
