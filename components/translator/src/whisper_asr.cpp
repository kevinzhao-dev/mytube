#include "whisper_asr.h"

#include "process_runner.h"
#include "whisper_json_importer.h"

#include <fstream>
#include <stdexcept>

namespace vt {
namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot read whisper JSON output: " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

WhisperAsrResult run_whispercpp_asr(const WhisperCppOptions& options,
                                    const std::filesystem::path& output_jsonl,
                                    const std::string& asr_backend_name,
                                    const CancellationCheck& cancellation_requested) {
    CommandSpec command = plan_whispercpp_asr(options);
    ProcessResult process = run_process(command, cancellation_requested);
    if (process.exit_code != 0) {
        throw std::runtime_error("whisper.cpp ASR failed with exit " +
                                 std::to_string(process.exit_code) + ": " + process.stderr_text);
    }

    const std::filesystem::path whisper_json = options.output_prefix.string() + ".json";
    std::vector<JsonlSegment> segments =
        import_whisper_json_segments(read_file(whisper_json), asr_backend_name);
    write_segments_jsonl(output_jsonl, segments);

    return WhisperAsrResult{command, whisper_json, output_jsonl, segments};
}

}  // namespace vt
