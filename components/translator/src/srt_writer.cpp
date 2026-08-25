#include "srt_writer.h"

#include "atomic_write.h"

#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace vt {

std::string format_srt_timestamp(std::int64_t milliseconds) {
    if (milliseconds < 0) {
        throw std::invalid_argument("SRT timestamp cannot be negative");
    }

    const std::int64_t hours = milliseconds / 3600000;
    milliseconds %= 3600000;
    const std::int64_t minutes = milliseconds / 60000;
    milliseconds %= 60000;
    const std::int64_t seconds = milliseconds / 1000;
    const std::int64_t millis = milliseconds % 1000;

    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << hours << ":"
        << std::setw(2) << minutes << ":"
        << std::setw(2) << seconds << ","
        << std::setw(3) << millis;
    return out.str();
}

std::string render_srt(const std::vector<SubtitleSegment>& segments) {
    std::ostringstream out;
    std::int64_t previous_end = -1;

    for (std::size_t index = 0; index < segments.size(); ++index) {
        const SubtitleSegment& segment = segments[index];
        if (segment.start_ms < 0 || segment.end_ms <= segment.start_ms) {
            throw std::invalid_argument("subtitle segment has invalid timestamps: " + segment.id);
        }
        if (previous_end > segment.start_ms) {
            throw std::invalid_argument("subtitle segments overlap at: " + segment.id);
        }

        out << (index + 1) << "\n"
            << format_srt_timestamp(segment.start_ms) << " --> "
            << format_srt_timestamp(segment.end_ms) << "\n"
            << segment.text << "\n\n";
        previous_end = segment.end_ms;
    }

    return out.str();
}

void write_srt_atomic(const std::filesystem::path& target,
                      const std::vector<SubtitleSegment>& segments) {
    atomic_write_text(target, render_srt(segments));
}

bool write_srt_atomic_if_absent(const std::filesystem::path& target,
                                const std::vector<SubtitleSegment>& segments) {
    return atomic_write_text_if_absent(target, render_srt(segments));
}

}  // namespace vt
