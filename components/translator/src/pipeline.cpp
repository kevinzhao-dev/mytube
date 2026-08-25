#include "pipeline.h"

#include "audio_extractor.h"
#include "job_db.h"
#include "jsonl_segments.h"
#include "process_runner.h"
#include "srt_writer.h"
#include "translator_client.h"
#include "whisper_asr.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace vt {
namespace {

struct Timer {
    std::int64_t started_at_ms = 0;
    std::chrono::steady_clock::time_point steady_started;
};

Timer start_timer() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return Timer{
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count(),
        std::chrono::steady_clock::now(),
    };
}

void throw_if_cancelled(const RunOptions& options) {
    if (options.cancellation_requested && options.cancellation_requested()) {
        throw std::runtime_error("pipeline cancelled");
    }
}

std::int64_t elapsed_ms(const Timer& timer) {
    const auto elapsed = std::chrono::steady_clock::now() - timer.steady_started;
    return std::max<std::int64_t>(
        1, std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

std::int64_t rough_token_count(const std::string& text) {
    std::int64_t codepoints = 0;
    for (unsigned char ch : text) {
        if ((ch & 0xc0) != 0x80) {
            ++codepoints;
        }
    }
    return std::max<std::int64_t>(1, (codepoints + 3) / 4);
}

void record_stage_event(JobDb& db,
                        const std::string& name,
                        const std::string& status,
                        const Timer& timer,
                        std::optional<std::int64_t> item_count = std::nullopt,
                        const std::string& error = "") {
    PerformanceEvent event;
    event.kind = "stage";
    event.name = name;
    event.status = status;
    event.started_at_ms = timer.started_at_ms;
    event.duration_ms = elapsed_ms(timer);
    event.item_count = item_count;
    event.error = error;
    db.record_performance_event(event);
}

void record_asr_process_event(JobDb& db,
                              const Timer& timer,
                              const std::string& backend_name,
                              const std::string& model,
                              const std::string& status,
                              std::optional<std::int64_t> segment_count,
                              const std::string& error = "") {
    PerformanceEvent event;
    event.kind = "process";
    event.name = backend_name;
    event.status = status;
    event.started_at_ms = timer.started_at_ms;
    event.duration_ms = elapsed_ms(timer);
    event.provider = backend_name;
    event.model = model;
    event.item_count = segment_count;
    event.error = error;
    db.record_performance_event(event);
}

void record_translator_metric(JobDb& db, const TranslatorMetric& metric) {
    PerformanceEvent event;
    event.kind = "llm_segment";
    event.name = "chat_completion";
    event.status = metric.status;
    event.started_at_ms = metric.started_at_ms;
    event.duration_ms = metric.duration_ms;
    event.provider = metric.provider;
    event.model = metric.model;
    event.segment_id = metric.segment_id;
    event.prompt_tokens = metric.prompt_tokens;
    event.completion_tokens = metric.completion_tokens;
    event.total_tokens = metric.total_tokens;
    event.tokens_per_second = metric.tokens_per_second;
    event.token_source = metric.token_source;
    event.error = metric.error;
    db.record_performance_event(event);
}

void record_fixture_llm_events(JobDb& db, const std::vector<JsonlSegment>& segments) {
    for (const JsonlSegment& segment : segments) {
        Timer timer = start_timer();
        PerformanceEvent event;
        event.kind = "llm_segment";
        event.name = "chat_completion";
        event.status = "succeeded";
        event.started_at_ms = timer.started_at_ms;
        event.duration_ms = 1;
        event.provider = "fixture";
        event.model = "fixture-translator";
        event.segment_id = segment.id;
        event.prompt_tokens = rough_token_count(segment.source_text);
        event.completion_tokens = rough_token_count(segment.target_text);
        event.total_tokens = *event.prompt_tokens + *event.completion_tokens;
        event.tokens_per_second = static_cast<double>(*event.completion_tokens);
        event.token_source = "estimated";
        db.record_performance_event(event);
    }
}

std::vector<JsonlSegment> fixture_asr_segments() {
    JsonlSegment first;
    first.id = "seg_000001";
    first.start_ms = 1000;
    first.end_ms = 2600;
    first.source_lang = "ja";
    first.source_text = u8"こんにちは";
    first.target_lang = "zh-TW";
    first.target_text = "";
    first.asr_backend = "fixture-asr";
    first.translator_backend = "";
    first.attempt = 1;

    JsonlSegment second;
    second.id = "seg_000002";
    second.start_ms = 3000;
    second.end_ms = 5000;
    second.source_lang = "ja";
    second.source_text = u8"大丈夫？";
    second.target_lang = "zh-TW";
    second.target_text = "";
    second.asr_backend = "fixture-asr";
    second.translator_backend = "";
    second.attempt = 1;

    return {first, second};
}

std::vector<JsonlSegment> fixture_translate_segments(std::vector<JsonlSegment> segments) {
    for (JsonlSegment& segment : segments) {
        segment.translator_backend = "fixture-translator";
        segment.attempt = 1;
        if (segment.source_text == u8"こんにちは") {
            segment.target_text = u8"你好";
        } else if (segment.source_text == u8"大丈夫？") {
            segment.target_text = u8"還好嗎？";
        } else {
            segment.target_text = segment.source_text;
        }
    }
    return segments;
}

std::vector<SubtitleSegment> to_source_subtitles(const std::vector<JsonlSegment>& segments) {
    std::vector<SubtitleSegment> subtitles;
    subtitles.reserve(segments.size());
    for (const JsonlSegment& segment : segments) {
        if (segment.end_ms <= segment.start_ms) {
            continue;
        }
        subtitles.push_back(
            SubtitleSegment{segment.id, segment.start_ms, segment.end_ms, segment.source_text});
    }
    return subtitles;
}

std::vector<SubtitleSegment> to_target_subtitles(const std::vector<JsonlSegment>& segments) {
    std::vector<SubtitleSegment> subtitles;
    subtitles.reserve(segments.size());
    for (const JsonlSegment& segment : segments) {
        if (segment.end_ms <= segment.start_ms) {
            continue;
        }
        subtitles.push_back(
            SubtitleSegment{segment.id, segment.start_ms, segment.end_ms, segment.target_text});
    }
    return subtitles;
}

bool translations_complete(const std::vector<JsonlSegment>& segments) {
    if (segments.empty()) {
        return false;
    }
    for (const JsonlSegment& segment : segments) {
        if (segment.target_text.empty()) {
            return false;
        }
    }
    return true;
}

bool translated_artifact_complete(const std::filesystem::path& translated_jsonl) {
    try {
        return translations_complete(read_segments_jsonl(translated_jsonl));
    } catch (const std::exception&) {
        return false;
    }
}

std::filesystem::path artifacts_dir_for(const PathPlan& plan) {
    return plan.workspace_dir / "artifacts";
}

std::filesystem::path asr_jsonl_path_for(const PathPlan& plan) {
    return artifacts_dir_for(plan) / "asr.ja.jsonl";
}

std::filesystem::path translated_jsonl_path_for(const PathPlan& plan) {
    return artifacts_dir_for(plan) / "translated.zh-TW.jsonl";
}

std::filesystem::path audio_wav_path_for(const PathPlan& plan) {
    return plan.workspace_dir / "audio.wav";
}

std::filesystem::path whisper_prefix_for(const PathPlan& plan) {
    return artifacts_dir_for(plan) / "whisper";
}

std::filesystem::path request_dir_for(const PathPlan& plan) {
    return plan.workspace_dir / "requests";
}

void validate_real_stage_options(const RunOptions& options) {
    if (options.whisper_model.empty()) {
        throw std::invalid_argument("--whisper-model is required unless --fixture is used");
    }
}

bool artifact_hash_matches(JobDb& db, const std::string& name,
                           const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) {
        return false;
    }
    const auto artifact = db.artifact(name);
    if (!artifact.has_value() || artifact->path != path.string()) {
        return false;
    }
    try {
        return artifact->content_hash == file_content_hash(path);
    } catch (const std::exception&) {
        return false;
    }
}

bool stage_artifact_ready(JobDb& db, const std::string& stage,
                          const std::string& artifact_name,
                          const std::filesystem::path& artifact_path) {
    return db.stage_status(stage) == StageStatus::Succeeded &&
           artifact_hash_matches(db, artifact_name, artifact_path);
}

bool export_artifacts_ready(JobDb& db, const PathPlan& plan, bool export_ja_srt) {
    if (db.stage_status("export") != StageStatus::Succeeded ||
        !artifact_hash_matches(db, "zh-TW.srt", plan.zh_srt_path)) {
        return false;
    }
    return !export_ja_srt || artifact_hash_matches(db, "ja.srt", plan.ja_srt_path);
}

bool completed_pipeline_artifacts_ready(JobDb& db,
                                        const PathPlan& plan,
                                        bool export_ja_srt,
                                        const std::filesystem::path& asr_jsonl,
                                        const std::filesystem::path& translated_jsonl) {
    return stage_artifact_ready(db, "asr", "asr.ja.jsonl", asr_jsonl) &&
           stage_artifact_ready(db, "translate", "translated.zh-TW.jsonl", translated_jsonl) &&
           export_artifacts_ready(db, plan, export_ja_srt) &&
           translated_artifact_complete(translated_jsonl);
}

void record_artifact_hash(JobDb& db, const std::string& name, const std::filesystem::path& path) {
    db.record_artifact(name, path.string(), file_content_hash(path));
}

void cleanup_completed_audio_artifact(const RunOptions& options, const PathPlan& plan) {
    if (!options.cleanup_completed_audio) {
        return;
    }

    std::error_code status_error;
    const std::filesystem::path audio_wav = audio_wav_path_for(plan);
    if (!std::filesystem::is_regular_file(audio_wav, status_error)) {
        return;
    }

    std::error_code remove_error;
    std::filesystem::remove(audio_wav, remove_error);
}

void export_subtitles(JobDb& db, const PathPlan& plan,
                      const std::vector<JsonlSegment>& translated_segments,
                      bool export_ja_srt,
                      bool preserve_existing_srt,
                      const CancellationCheck& cancellation_requested) {
    Timer timer = start_timer();
    db.set_stage_status("export", StageStatus::Running);
    try {
        if (cancellation_requested && cancellation_requested()) {
            throw std::runtime_error("pipeline cancelled");
        }
        const std::vector<SubtitleSegment> target_subtitles =
            to_target_subtitles(translated_segments);
        if (preserve_existing_srt) {
            if (!write_srt_atomic_if_absent(plan.zh_srt_path, target_subtitles)) {
                throw SubtitleDestinationExists(plan.zh_srt_path);
            }
        } else {
            write_srt_atomic(plan.zh_srt_path, target_subtitles);
        }
        record_artifact_hash(db, "zh-TW.srt", plan.zh_srt_path);
        if (export_ja_srt) {
            if (cancellation_requested && cancellation_requested()) {
                throw std::runtime_error("pipeline cancelled");
            }
            write_srt_atomic(plan.ja_srt_path, to_source_subtitles(translated_segments));
            record_artifact_hash(db, "ja.srt", plan.ja_srt_path);
        }
        db.set_stage_status("export", StageStatus::Succeeded);
        record_stage_event(db, "export", "succeeded", timer,
                           static_cast<std::int64_t>(translated_segments.size()));
    } catch (const SubtitleDestinationExists& error) {
        db.set_stage_status("export", StageStatus::Partial);
        record_stage_event(db, "export", "skipped", timer, std::nullopt, error.what());
        throw;
    } catch (const std::exception& error) {
        db.set_stage_status("export", StageStatus::Failed);
        record_stage_event(db, "export", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

void run_fixture_audio_stage_impl(JobDb& db) {
    if (db.stage_status("audio") == StageStatus::Succeeded) {
        return;
    }

    Timer timer = start_timer();
    db.set_stage_status("audio", StageStatus::Running);
    db.set_stage_status("audio", StageStatus::Succeeded);
    record_stage_event(db, "audio", "succeeded", timer);
}

void run_real_audio_stage_impl(const RunOptions& options, const PathPlan& plan, JobDb& db) {
    const std::filesystem::path audio_wav = audio_wav_path_for(plan);
    if (options.resume && stage_artifact_ready(db, "audio", "audio.wav", audio_wav)) {
        return;
    }

    Timer timer = start_timer();
    db.set_stage_status("audio", StageStatus::Running);
    try {
        (void)extract_audio_with_ffmpeg(
            options.ffmpeg_executable,
            plan.input_path,
            audio_wav,
            options.cancellation_requested,
            options.input_file_descriptor);
        record_artifact_hash(db, "audio.wav", audio_wav);
        db.set_stage_status("audio", StageStatus::Succeeded);
        record_stage_event(db, "audio", "succeeded", timer);
    } catch (const std::exception& error) {
        db.set_stage_status("audio", StageStatus::Failed);
        record_stage_event(db, "audio", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

std::vector<JsonlSegment> run_fixture_asr_stage_impl(const RunOptions& options,
                                                     const PathPlan& plan,
                                                     JobDb& db) {
    const std::filesystem::path asr_jsonl = asr_jsonl_path_for(plan);
    if (options.resume && stage_artifact_ready(db, "asr", "asr.ja.jsonl", asr_jsonl)) {
        return read_segments_jsonl(asr_jsonl);
    }

    Timer timer = start_timer();
    db.set_stage_status("asr", StageStatus::Running);
    try {
        std::vector<JsonlSegment> asr_segments = fixture_asr_segments();
        write_segments_jsonl(asr_jsonl, asr_segments);
        record_artifact_hash(db, "asr.ja.jsonl", asr_jsonl);
        db.set_stage_status("asr", StageStatus::Succeeded);
        record_stage_event(db, "asr", "succeeded", timer,
                           static_cast<std::int64_t>(asr_segments.size()));
        return asr_segments;
    } catch (const std::exception& error) {
        db.set_stage_status("asr", StageStatus::Failed);
        record_stage_event(db, "asr", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

std::vector<JsonlSegment> run_real_asr_stage_impl(const RunOptions& options,
                                                  const PathPlan& plan,
                                                  JobDb& db) {
    validate_real_stage_options(options);

    const std::filesystem::path asr_jsonl = asr_jsonl_path_for(plan);
    if (options.resume && stage_artifact_ready(db, "asr", "asr.ja.jsonl", asr_jsonl)) {
        return read_segments_jsonl(asr_jsonl);
    }

    Timer timer = start_timer();
    db.set_stage_status("asr", StageStatus::Running);
    try {
        WhisperCppOptions whisper_options;
        whisper_options.executable = options.whisper_executable;
        whisper_options.model_path = options.whisper_model;
        whisper_options.audio_path = audio_wav_path_for(plan);
        whisper_options.output_prefix = whisper_prefix_for(plan);
        whisper_options.language = "ja";
        WhisperAsrResult asr = run_whispercpp_asr(
            whisper_options,
            asr_jsonl,
            "whispercpp",
            options.cancellation_requested);
        std::vector<JsonlSegment> asr_segments = asr.segments;
        record_asr_process_event(db, timer, "whispercpp",
                                 options.whisper_model.filename().string(), "succeeded",
                                 static_cast<std::int64_t>(asr_segments.size()));
        record_artifact_hash(db, "asr.ja.jsonl", asr_jsonl);
        db.set_stage_status("asr", StageStatus::Succeeded);
        record_stage_event(db, "asr", "succeeded", timer,
                           static_cast<std::int64_t>(asr_segments.size()));
        return asr_segments;
    } catch (const std::exception& error) {
        record_asr_process_event(db, timer, "whispercpp",
                                 options.whisper_model.filename().string(), "failed",
                                 std::nullopt, error.what());
        db.set_stage_status("asr", StageStatus::Failed);
        record_stage_event(db, "asr", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

std::vector<JsonlSegment> run_fixture_translate_stage_impl(const RunOptions& options,
                                                           const PathPlan& plan,
                                                           JobDb& db) {
    const std::filesystem::path translated_jsonl = translated_jsonl_path_for(plan);
    if (options.resume &&
        stage_artifact_ready(db, "translate", "translated.zh-TW.jsonl", translated_jsonl)) {
        std::vector<JsonlSegment> translated_segments = read_segments_jsonl(translated_jsonl);
        if (translations_complete(translated_segments)) {
            return translated_segments;
        }
    }

    Timer timer = start_timer();
    db.set_stage_status("translate", StageStatus::Running);
    try {
        std::vector<JsonlSegment> asr_segments = read_segments_jsonl(asr_jsonl_path_for(plan));
        std::vector<JsonlSegment> translated_segments = fixture_translate_segments(asr_segments);
        write_segments_jsonl(translated_jsonl, translated_segments);
        record_fixture_llm_events(db, translated_segments);
        record_artifact_hash(db, "translated.zh-TW.jsonl", translated_jsonl);
        db.set_stage_status("translate", StageStatus::Succeeded);
        record_stage_event(db, "translate", "succeeded", timer,
                           static_cast<std::int64_t>(translated_segments.size()));
        return translated_segments;
    } catch (const std::exception& error) {
        db.set_stage_status("translate", StageStatus::Failed);
        record_stage_event(db, "translate", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

std::vector<JsonlSegment> run_real_translate_stage_impl(const RunOptions& options,
                                                        const PathPlan& plan,
                                                        JobDb& db) {
    const std::filesystem::path translated_jsonl = translated_jsonl_path_for(plan);
    if (options.resume &&
        stage_artifact_ready(db, "translate", "translated.zh-TW.jsonl", translated_jsonl)) {
        std::vector<JsonlSegment> translated_segments = read_segments_jsonl(translated_jsonl);
        if (translations_complete(translated_segments)) {
            return translated_segments;
        }
    }

    Timer timer = start_timer();
    db.set_stage_status("translate", StageStatus::Running);
    try {
        std::vector<JsonlSegment> asr_segments = read_segments_jsonl(asr_jsonl_path_for(plan));
        TranslatorConfig translator;
        translator.curl_executable = options.curl_executable;
        translator.endpoint = options.translator_endpoint;
        translator.request_dir = request_dir_for(plan);
        translator.metrics_callback = [&](const TranslatorMetric& metric) {
            record_translator_metric(db, metric);
        };
        translator.cancellation_requested = options.cancellation_requested;
        std::vector<JsonlSegment> translated_segments =
            translate_segments_openai_compatible(asr_segments, translator, translated_jsonl);
        record_artifact_hash(db, "translated.zh-TW.jsonl", translated_jsonl);
        db.set_stage_status("translate", StageStatus::Succeeded);
        record_stage_event(db, "translate", "succeeded", timer,
                           static_cast<std::int64_t>(translated_segments.size()));
        return translated_segments;
    } catch (const std::exception& error) {
        db.set_stage_status("translate", StageStatus::Failed);
        record_stage_event(db, "translate", "failed", timer, std::nullopt, error.what());
        throw;
    }
}

void run_export_stage_impl(const RunOptions& options, const PathPlan& plan, JobDb& db) {
    const std::filesystem::path translated_jsonl = translated_jsonl_path_for(plan);
    if (options.resume && export_artifacts_ready(db, plan, options.export_ja_srt) &&
        translated_artifact_complete(translated_jsonl)) {
        cleanup_completed_audio_artifact(options, plan);
        return;
    }

    std::vector<JsonlSegment> translated_segments = read_segments_jsonl(translated_jsonl);
    throw_if_cancelled(options);
    export_subtitles(
        db,
        plan,
        translated_segments,
        options.export_ja_srt,
        options.preserve_existing_srt,
        options.cancellation_requested);
    cleanup_completed_audio_artifact(options, plan);
}

RunResult run_fixture_pipeline(const RunOptions& options,
                               const PathPlan& plan,
                               JobDb& db,
                               const std::filesystem::path& asr_jsonl,
                               const std::filesystem::path& translated_jsonl) {
    if (options.resume &&
        completed_pipeline_artifacts_ready(
            db, plan, options.export_ja_srt, asr_jsonl, translated_jsonl)) {
        cleanup_completed_audio_artifact(options, plan);
        return RunResult{plan};
    }

    std::vector<JsonlSegment> asr_segments;
    {
        Timer timer = start_timer();
        db.set_stage_status("asr", StageStatus::Running);
        try {
            asr_segments = fixture_asr_segments();
            write_segments_jsonl(asr_jsonl, asr_segments);
            record_artifact_hash(db, "asr.ja.jsonl", asr_jsonl);
            db.set_stage_status("asr", StageStatus::Succeeded);
            record_stage_event(db, "asr", "succeeded", timer,
                               static_cast<std::int64_t>(asr_segments.size()));
        } catch (const std::exception& error) {
            db.set_stage_status("asr", StageStatus::Failed);
            record_stage_event(db, "asr", "failed", timer, std::nullopt, error.what());
            throw;
        }
    }

    std::vector<JsonlSegment> translated_segments;
    {
        Timer timer = start_timer();
        db.set_stage_status("translate", StageStatus::Running);
        try {
            translated_segments = fixture_translate_segments(asr_segments);
            write_segments_jsonl(translated_jsonl, translated_segments);
            record_fixture_llm_events(db, translated_segments);
            record_artifact_hash(db, "translated.zh-TW.jsonl", translated_jsonl);
            db.set_stage_status("translate", StageStatus::Succeeded);
            record_stage_event(db, "translate", "succeeded", timer,
                               static_cast<std::int64_t>(translated_segments.size()));
        } catch (const std::exception& error) {
            db.set_stage_status("translate", StageStatus::Failed);
            record_stage_event(db, "translate", "failed", timer, std::nullopt, error.what());
            throw;
        }
    }

    throw_if_cancelled(options);
    export_subtitles(
        db,
        plan,
        translated_segments,
        options.export_ja_srt,
        options.preserve_existing_srt,
        options.cancellation_requested);
    cleanup_completed_audio_artifact(options, plan);
    return RunResult{plan};
}

RunResult run_real_pipeline(const RunOptions& options,
                            const PathPlan& plan,
                            JobDb& db,
                            const std::filesystem::path& artifacts_dir,
                            const std::filesystem::path& asr_jsonl,
                            const std::filesystem::path& translated_jsonl) {
    if (options.whisper_model.empty()) {
        throw std::invalid_argument("--whisper-model is required unless --fixture is used");
    }

    const std::filesystem::path audio_wav = plan.workspace_dir / "audio.wav";
    const std::filesystem::path whisper_prefix = artifacts_dir / "whisper";
    const std::filesystem::path request_dir = plan.workspace_dir / "requests";
    const bool asr_artifact_ready =
        options.resume && stage_artifact_ready(db, "asr", "asr.ja.jsonl", asr_jsonl);

    if (options.resume &&
        completed_pipeline_artifacts_ready(
            db, plan, options.export_ja_srt, asr_jsonl, translated_jsonl)) {
        cleanup_completed_audio_artifact(options, plan);
        return RunResult{plan};
    }

    if (!options.resume ||
        (!asr_artifact_ready && !stage_artifact_ready(db, "audio", "audio.wav", audio_wav))) {
        Timer timer = start_timer();
        db.set_stage_status("audio", StageStatus::Running);
        try {
            (void)extract_audio_with_ffmpeg(
                options.ffmpeg_executable,
                plan.input_path,
                audio_wav,
                options.cancellation_requested,
                options.input_file_descriptor);
            record_artifact_hash(db, "audio.wav", audio_wav);
            db.set_stage_status("audio", StageStatus::Succeeded);
            record_stage_event(db, "audio", "succeeded", timer);
        } catch (const std::exception& error) {
            db.set_stage_status("audio", StageStatus::Failed);
            record_stage_event(db, "audio", "failed", timer, std::nullopt, error.what());
            throw;
        }
    }

    std::vector<JsonlSegment> asr_segments;
    if (asr_artifact_ready) {
        asr_segments = read_segments_jsonl(asr_jsonl);
    } else {
        Timer timer = start_timer();
        db.set_stage_status("asr", StageStatus::Running);
        try {
            WhisperCppOptions whisper_options;
            whisper_options.executable = options.whisper_executable;
            whisper_options.model_path = options.whisper_model;
            whisper_options.audio_path = audio_wav;
            whisper_options.output_prefix = whisper_prefix;
            whisper_options.language = "ja";
            WhisperAsrResult asr = run_whispercpp_asr(
                whisper_options,
                asr_jsonl,
                "whispercpp",
                options.cancellation_requested);
            asr_segments = asr.segments;
            record_asr_process_event(db, timer, "whispercpp",
                                     options.whisper_model.filename().string(), "succeeded",
                                     static_cast<std::int64_t>(asr_segments.size()));
            record_artifact_hash(db, "asr.ja.jsonl", asr_jsonl);
            db.set_stage_status("asr", StageStatus::Succeeded);
            record_stage_event(db, "asr", "succeeded", timer,
                               static_cast<std::int64_t>(asr_segments.size()));
        } catch (const std::exception& error) {
            record_asr_process_event(db, timer, "whispercpp",
                                     options.whisper_model.filename().string(), "failed",
                                     std::nullopt, error.what());
            db.set_stage_status("asr", StageStatus::Failed);
            record_stage_event(db, "asr", "failed", timer, std::nullopt, error.what());
            throw;
        }
    }

    std::vector<JsonlSegment> translated_segments;
    bool translation_ran = false;
    if (options.resume &&
        stage_artifact_ready(db, "translate", "translated.zh-TW.jsonl", translated_jsonl)) {
        translated_segments = read_segments_jsonl(translated_jsonl);
    }

    if (!options.resume || !translations_complete(translated_segments)) {
        Timer timer = start_timer();
        db.set_stage_status("translate", StageStatus::Running);
        try {
            TranslatorConfig translator;
            translator.curl_executable = options.curl_executable;
            translator.endpoint = options.translator_endpoint;
            translator.request_dir = request_dir;
            translator.metrics_callback = [&](const TranslatorMetric& metric) {
                record_translator_metric(db, metric);
            };
            translator.cancellation_requested = options.cancellation_requested;
            translated_segments =
                translate_segments_openai_compatible(asr_segments, translator, translated_jsonl);
            translation_ran = true;
            record_artifact_hash(db, "translated.zh-TW.jsonl", translated_jsonl);
            db.set_stage_status("translate", StageStatus::Succeeded);
            record_stage_event(db, "translate", "succeeded", timer,
                               static_cast<std::int64_t>(translated_segments.size()));
        } catch (const std::exception& error) {
            db.set_stage_status("translate", StageStatus::Failed);
            record_stage_event(db, "translate", "failed", timer, std::nullopt, error.what());
            throw;
        }
    }

    if (translation_ran || !options.resume || db.stage_status("export") != StageStatus::Succeeded ||
        !export_artifacts_ready(db, plan, options.export_ja_srt)) {
        throw_if_cancelled(options);
        export_subtitles(
            db,
            plan,
            translated_segments,
            options.export_ja_srt,
            options.preserve_existing_srt,
            options.cancellation_requested);
    }

    cleanup_completed_audio_artifact(options, plan);
    return RunResult{plan};
}

}  // namespace

PathPlan prepare_pipeline_workspace(const RunOptions& options) {
    PathPlan plan = create_path_plan(
        options.input_path,
        options.workspace_root,
        options.input_file_descriptor);
    if (!options.zh_srt_path_override.empty()) {
        plan.zh_srt_path = options.zh_srt_path_override;
    }
    if (!options.ja_srt_path_override.empty()) {
        plan.ja_srt_path = options.ja_srt_path_override;
    }
    std::filesystem::create_directories(artifacts_dir_for(plan));

    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();
    db.upsert_job(plan.input_path.string(), plan.content_hash);
    return plan;
}

void run_audio_stage(const RunOptions& options, const PathPlan& plan) {
    std::filesystem::create_directories(artifacts_dir_for(plan));
    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();
    db.upsert_job(plan.input_path.string(), plan.content_hash);

    if (options.fixture) {
        run_fixture_audio_stage_impl(db);
    } else {
        run_real_audio_stage_impl(options, plan, db);
    }
}

void run_asr_stage(const RunOptions& options, const PathPlan& plan) {
    std::filesystem::create_directories(artifacts_dir_for(plan));
    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();
    db.upsert_job(plan.input_path.string(), plan.content_hash);

    if (options.fixture) {
        (void)run_fixture_asr_stage_impl(options, plan, db);
    } else {
        (void)run_real_asr_stage_impl(options, plan, db);
    }
}

void run_translate_stage(const RunOptions& options, const PathPlan& plan) {
    std::filesystem::create_directories(artifacts_dir_for(plan));
    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();
    db.upsert_job(plan.input_path.string(), plan.content_hash);

    if (options.fixture) {
        (void)run_fixture_translate_stage_impl(options, plan, db);
    } else {
        (void)run_real_translate_stage_impl(options, plan, db);
    }
}

void run_export_stage(const RunOptions& options, const PathPlan& plan) {
    std::filesystem::create_directories(artifacts_dir_for(plan));
    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();
    db.upsert_job(plan.input_path.string(), plan.content_hash);
    run_export_stage_impl(options, plan, db);
}

RunResult run_pipeline(const RunOptions& options) {
    PathPlan plan = prepare_pipeline_workspace(options);
    const std::filesystem::path artifacts_dir = artifacts_dir_for(plan);
    const std::filesystem::path asr_jsonl = asr_jsonl_path_for(plan);
    const std::filesystem::path translated_jsonl = translated_jsonl_path_for(plan);

    JobDb db = JobDb::open(plan.job_db_path);
    db.initialize();

    if (options.fixture) {
        return run_fixture_pipeline(options, plan, db, asr_jsonl, translated_jsonl);
    }
    return run_real_pipeline(options, plan, db, artifacts_dir, asr_jsonl, translated_jsonl);
}

}  // namespace vt
