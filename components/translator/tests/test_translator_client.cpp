#include "jsonl_segments.h"
#include "translator_client.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_translator_client_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_fake_curl(const fs::path& script, const std::string& content) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "cat <<'JSON'\n"
        << "{\"choices\":[{\"message\":{\"content\":\"" << content << "\"}}]}\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_custom_response_curl(const fs::path& script, const std::string& response_json) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "cat <<'JSON'\n"
        << response_json << "\n"
        << "JSON\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_failing_curl(const fs::path& script) {
    std::ofstream out(script, std::ios::binary);
    out << "#!/bin/sh\n"
        << "printf 'curl failed' >&2\n"
        << "exit 22\n";
    fs::permissions(script, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

vt::JsonlSegment make_segment() {
    vt::JsonlSegment segment;
    segment.id = "seg_000001";
    segment.start_ms = 1000;
    segment.end_ms = 2000;
    segment.source_lang = "ja";
    segment.source_text = u8"こんにちは";
    segment.target_lang = "zh-TW";
    segment.target_text = "";
    segment.asr_backend = "fixture-asr";
    segment.translator_backend = "";
    segment.attempt = 1;
    return segment;
}

void test_translates_segments_and_writes_jsonl() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    fs::path output_jsonl = dir / "translated.zh-TW.jsonl";
    write_fake_curl(fake_curl, u8"你好");

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_ollama_translator("qwen3.8:27b");
    config.request_dir = dir / "requests";

    std::vector<vt::JsonlSegment> translated =
        vt::translate_segments_openai_compatible({make_segment()}, config, output_jsonl);

    expect(translated.size() == 1, "one segment should translate");
    expect(translated[0].target_text == u8"你好", "translated text should come from response");
    expect(translated[0].translator_backend == "ollama:qwen3.8:27b",
           "translator backend should be recorded");
    expect(fs::exists(output_jsonl), "translated JSONL should be written");
    expect(fs::exists(config.request_dir / "seg_000001.request.json"),
           "request JSON should be saved for debugging");
    std::ifstream request_file(config.request_dir / "seg_000001.request.json", std::ios::binary);
    const std::string request_body{std::istreambuf_iterator<char>(request_file),
                                   std::istreambuf_iterator<char>()};
    expect(request_body.find("\"max_tokens\":96") != std::string::npos,
           "request JSON should cap generated tokens");
    expect(vt::read_segments_jsonl(output_jsonl)[0].target_text == u8"你好",
           "translated JSONL should round-trip");
}

void test_emits_estimated_segment_metric_when_usage_missing() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    fs::path output_jsonl = dir / "translated.zh-TW.jsonl";
    write_fake_curl(fake_curl, u8"你好");

    std::vector<vt::TranslatorMetric> metrics;
    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_ollama_translator("qwen3.8:27b");
    config.request_dir = dir / "requests";
    config.metrics_callback = [&](const vt::TranslatorMetric& metric) {
        metrics.push_back(metric);
    };

    (void)vt::translate_segments_openai_compatible({make_segment()}, config, output_jsonl);

    expect(metrics.size() == 1, "one metric should be emitted");
    expect(metrics[0].segment_id == "seg_000001", "segment ID should be recorded");
    expect(metrics[0].status == "succeeded", "metric should succeed");
    expect(metrics[0].provider == "ollama", "provider should be recorded");
    expect(metrics[0].model == "qwen3.8:27b", "model should be recorded");
    expect(metrics[0].token_source == "estimated", "missing usage should estimate tokens");
    expect(metrics[0].prompt_tokens.has_value(), "estimated prompt tokens should exist");
    expect(metrics[0].completion_tokens.has_value(), "estimated completion tokens should exist");
    expect(metrics[0].total_tokens.has_value(), "estimated total tokens should exist");
    expect(metrics[0].tokens_per_second.has_value(), "throughput should exist");
}

void test_emits_usage_segment_metric_when_response_includes_usage() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_custom_response_curl(
        fake_curl,
        "{\"usage\":{\"prompt_tokens\":11,\"completion_tokens\":5,\"total_tokens\":16},"
        "\"choices\":[{\"message\":{\"content\":\"你好\"}}]}");

    std::vector<vt::TranslatorMetric> metrics;
    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_llamacpp_translator("qwen3.8-27b-local");
    config.request_dir = dir / "requests";
    config.metrics_callback = [&](const vt::TranslatorMetric& metric) {
        metrics.push_back(metric);
    };

    (void)vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");

    expect(metrics.size() == 1, "one usage metric should be emitted");
    expect(metrics[0].token_source == "usage", "usage token source should be recorded");
    expect(metrics[0].prompt_tokens.value() == 11, "prompt usage should be recorded");
    expect(metrics[0].completion_tokens.value() == 5, "completion usage should be recorded");
    expect(metrics[0].total_tokens.value() == 16, "total usage should be recorded");
    expect(metrics[0].tokens_per_second.has_value(), "usage throughput should exist");
}

void test_decodes_escaped_response_content() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_fake_curl(fake_curl, "quote: \\\"OK\\\"");

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_llamacpp_translator("qwen-translation");
    config.request_dir = dir / "requests";

    std::vector<vt::JsonlSegment> translated =
        vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");

    expect(translated[0].target_text == "quote: \"OK\"", "escaped content should decode");
}

void test_llamacpp_request_disables_thinking() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_fake_curl(fake_curl, u8"你好");

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_llamacpp_translator("qwen3.8-27b-local");
    config.request_dir = dir / "requests";

    (void)vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");

    std::ifstream request_file(config.request_dir / "seg_000001.request.json", std::ios::binary);
    const std::string request_body{std::istreambuf_iterator<char>(request_file),
                                   std::istreambuf_iterator<char>()};
    expect(request_body.find("\"chat_template_kwargs\":{\"enable_thinking\":false}") !=
               std::string::npos,
           "llama.cpp request JSON should disable thinking mode");
}

void test_request_json_replaces_invalid_utf8() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_fake_curl(fake_curl, u8"睡覺");

    vt::JsonlSegment segment = make_segment();
    segment.source_text = std::string(u8"寝") + std::string("\xe5\xaf", 2);

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_llamacpp_translator("qwen3.8-27b-local");
    config.request_dir = dir / "requests";

    (void)vt::translate_segments_openai_compatible({segment}, config, dir / "out.jsonl");

    std::ifstream request_file(config.request_dir / "seg_000001.request.json",
                               std::ios::binary);
    const std::string request_body{std::istreambuf_iterator<char>(request_file),
                                   std::istreambuf_iterator<char>()};
    expect(request_body.find(std::string("\xe5\xaf\"", 3)) == std::string::npos,
           "request JSON should not contain truncated UTF-8 before the closing quote");
    expect(request_body.find(std::string("\xef\xbf\xbd", 3)) != std::string::npos,
           "invalid UTF-8 should be replaced before sending translator request JSON");
}

void test_throws_on_curl_failure() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_failing_curl(fake_curl);

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_ollama_translator("qwen3.8:27b");
    config.request_dir = dir / "requests";
    std::vector<vt::TranslatorMetric> metrics;
    config.metrics_callback = [&](const vt::TranslatorMetric& metric) {
        metrics.push_back(metric);
    };

    bool rejected = false;
    try {
        (void)vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find("curl failed") != std::string::npos;
    }

    expect(rejected, "curl stderr should be included in failure");
    expect(metrics.size() == 1, "failed request should emit one metric");
    expect(metrics[0].status == "failed", "failed request metric should be marked failed");
    expect(metrics[0].token_source == "unavailable",
           "failed request metric should mark tokens unavailable");
    expect(metrics[0].error.find("curl failed") != std::string::npos,
           "failed request metric should include stderr");
}

void test_throws_on_empty_translation_content() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    write_custom_response_curl(
        fake_curl,
        "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"\","
        "\"reasoning_content\":\"thinking only\"}}]}");

    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.endpoint = vt::plan_llamacpp_translator("qwen3.8-27b-local");
    config.request_dir = dir / "requests";

    int calls = 0;
    config.metrics_callback = [&](const vt::TranslatorMetric&) { ++calls; };
    bool rejected = false;
    try {
        (void)vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()).find("empty translation content") !=
                   std::string::npos;
    }

    expect(rejected, "empty translation content should be rejected");
    expect(calls == 2, "persistent empty response must stop after two calls");
    expect(!fs::exists(dir / "out.jsonl"), "failure must not publish empty subtitles");
}

void test_retries_only_empty_segment_once() {
    fs::path dir = make_case_dir();
    fs::path fake_curl = dir / "fake-curl";
    std::ofstream script(fake_curl);
    script << "#!/bin/sh\n"
           << "case \"$(cat \"${8#@}\")\" in\n"
           << "*請務必*) printf '%s' '{\"choices\":[{\"message\":{\"content\":\"好了，波羅羅\"}}]}' ;;\n"
           << "*) printf '%s' '{\"choices\":[{\"message\":{\"content\":\" \\n\"}}]}' ;;\n"
           << "esac\n";
    script.close();
    fs::permissions(fake_curl, fs::perms::owner_all);
    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.request_dir = dir / "requests";
    std::vector<vt::TranslatorMetric> metrics;
    config.metrics_callback = [&](const vt::TranslatorMetric& m) { metrics.push_back(m); };
    const auto result = vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");
    expect(result[0].target_text == "好了，波羅羅", "empty response should recover on clarification");
    expect(metrics.size() == 2 && metrics[0].status == "failed" && metrics[1].status == "succeeded",
           "both calls must retain metrics");
}

void test_cancellation_prevents_empty_retry() {
    const auto dir = make_case_dir();
    const auto fake_curl = dir / "fake-curl";
    write_fake_curl(fake_curl, "");
    vt::TranslatorConfig config;
    config.curl_executable = fake_curl;
    config.request_dir = dir / "requests";
    bool cancelled = false;
    int calls = 0;
    config.cancellation_requested = [&] { return cancelled; };
    config.metrics_callback = [&](const vt::TranslatorMetric&) { ++calls; cancelled = true; };
    bool rejected = false;
    try {
        vt::translate_segments_openai_compatible({make_segment()}, config, dir / "out.jsonl");
    } catch (const std::runtime_error& e) {
        rejected = std::string(e.what()) == "process cancelled";
    }
    expect(rejected && calls == 1, "cancellation after first empty response must prevent retry");
}

}  // namespace

int main() {
    try {
        test_translates_segments_and_writes_jsonl();
        test_emits_estimated_segment_metric_when_usage_missing();
        test_emits_usage_segment_metric_when_response_includes_usage();
        test_decodes_escaped_response_content();
        test_llamacpp_request_disables_thinking();
        test_request_json_replaces_invalid_utf8();
        test_throws_on_curl_failure();
        test_throws_on_empty_translation_content();
        test_retries_only_empty_segment_once();
        test_cancellation_prevents_empty_retry();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
