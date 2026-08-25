#include "whisper_json_importer.h"

#include "utf8.h"

#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace vt {
namespace {

void skip_spaces(const std::string& body, std::size_t& index) {
    while (index < body.size() &&
           std::isspace(static_cast<unsigned char>(body[index])) != 0) {
        ++index;
    }
}

std::string parse_json_string_at(const std::string& body, std::size_t& index) {
    skip_spaces(body, index);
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
                throw std::invalid_argument("unsupported JSON escape in whisper output");
        }
    }
    throw std::invalid_argument("unterminated JSON string");
}

std::int64_t parse_json_integer_at(const std::string& body, std::size_t& index) {
    skip_spaces(body, index);
    const std::size_t start = index;
    if (index < body.size() && body[index] == '-') {
        ++index;
    }
    while (index < body.size() &&
           std::isdigit(static_cast<unsigned char>(body[index])) != 0) {
        ++index;
    }
    if (start == index || (body[start] == '-' && start + 1 == index)) {
        throw std::invalid_argument("expected JSON integer");
    }
    return std::stoll(body.substr(start, index - start));
}

std::size_t find_required(const std::string& body, const std::string& needle,
                          std::size_t start = 0) {
    const std::size_t found = body.find(needle, start);
    if (found == std::string::npos) {
        throw std::invalid_argument("missing whisper JSON field: " + needle);
    }
    return found;
}

std::size_t find_matching(const std::string& body, std::size_t open_index,
                          char open_char, char close_char) {
    int depth = 0;
    bool in_string = false;
    bool escaped = false;

    for (std::size_t index = open_index; index < body.size(); ++index) {
        const char ch = body[index];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }

        if (ch == '"') {
            in_string = true;
            continue;
        }
        if (ch == open_char) {
            ++depth;
        } else if (ch == close_char) {
            --depth;
            if (depth == 0) {
                return index;
            }
        }
    }

    throw std::invalid_argument("unbalanced whisper JSON structure");
}

std::string trim_ascii_spaces(std::string value) {
    std::size_t start = 0;
    while (start < value.size() &&
           std::isspace(static_cast<unsigned char>(value[start])) != 0) {
        ++start;
    }
    std::size_t end = value.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }
    return value.substr(start, end - start);
}

std::string segment_id(std::size_t index) {
    std::ostringstream out;
    out << "seg_" << std::setw(6) << std::setfill('0') << index;
    return out.str();
}

std::int64_t parse_named_offset(const std::string& object, const std::string& name) {
    const std::size_t field = find_required(object, "\"" + name + "\"");
    std::size_t colon = find_required(object, ":", field) + 1;
    return parse_json_integer_at(object, colon);
}

std::string parse_named_string(const std::string& object, const std::string& name) {
    const std::size_t field = find_required(object, "\"" + name + "\"");
    std::size_t colon = find_required(object, ":", field) + 1;
    return parse_json_string_at(object, colon);
}

JsonlSegment parse_transcription_object(const std::string& object,
                                        std::size_t segment_number,
                                        const std::string& asr_backend) {
    const std::size_t offsets_key = find_required(object, "\"offsets\"");
    const std::size_t offsets_open = find_required(object, "{", offsets_key);
    const std::size_t offsets_close = find_matching(object, offsets_open, '{', '}');
    const std::string offsets = object.substr(offsets_open, offsets_close - offsets_open + 1);

    JsonlSegment segment;
    segment.id = segment_id(segment_number);
    segment.start_ms = parse_named_offset(offsets, "from");
    segment.end_ms = parse_named_offset(offsets, "to");
    segment.source_lang = "ja";
    segment.source_text =
        replace_invalid_utf8(trim_ascii_spaces(parse_named_string(object, "text")));
    segment.target_lang = "zh-TW";
    segment.target_text = "";
    segment.asr_backend = asr_backend;
    segment.translator_backend = "";
    segment.attempt = 1;
    return segment;
}

}  // namespace

std::vector<JsonlSegment> import_whisper_json_segments(const std::string& body,
                                                       const std::string& asr_backend) {
    const std::size_t transcription_key = find_required(body, "\"transcription\"");
    const std::size_t array_open = find_required(body, "[", transcription_key);
    const std::size_t array_close = find_matching(body, array_open, '[', ']');

    std::vector<JsonlSegment> segments;
    std::size_t cursor = array_open + 1;
    while (cursor < array_close) {
        skip_spaces(body, cursor);
        if (cursor >= array_close) {
            break;
        }
        if (body[cursor] == ',') {
            ++cursor;
            continue;
        }
        if (body[cursor] != '{') {
            throw std::invalid_argument("expected transcription object");
        }
        const std::size_t object_close = find_matching(body, cursor, '{', '}');
        const std::string object = body.substr(cursor, object_close - cursor + 1);
        segments.push_back(parse_transcription_object(object, segments.size() + 1, asr_backend));
        cursor = object_close + 1;
    }

    return segments;
}

}  // namespace vt
