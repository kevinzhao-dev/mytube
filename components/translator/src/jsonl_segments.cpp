#include "jsonl_segments.h"

#include "atomic_write.h"
#include "utf8.h"

#include <cctype>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>

namespace vt {
namespace {

enum class JsonKind {
    String,
    Number,
    Null,
};

struct JsonValue {
    JsonKind kind;
    std::string text;
    std::int64_t number;
};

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
                if (ch < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(ch) << std::dec;
                } else {
                    out << static_cast<char>(ch);
                }
                break;
        }
    }
    return out.str();
}

void skip_spaces(const std::string& line, std::size_t& index) {
    while (index < line.size() &&
           std::isspace(static_cast<unsigned char>(line[index])) != 0) {
        ++index;
    }
}

void expect_char(const std::string& line, std::size_t& index, char expected) {
    skip_spaces(line, index);
    if (index >= line.size() || line[index] != expected) {
        throw std::invalid_argument("invalid JSONL segment object");
    }
    ++index;
}

std::string parse_json_string(const std::string& line, std::size_t& index) {
    expect_char(line, index, '"');
    std::string out;
    while (index < line.size()) {
        const char ch = line[index++];
        if (ch == '"') {
            return out;
        }
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (index >= line.size()) {
            throw std::invalid_argument("unterminated JSON escape");
        }
        const char escaped = line[index++];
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
                throw std::invalid_argument("unsupported JSON escape");
        }
    }
    throw std::invalid_argument("unterminated JSON string");
}

std::int64_t parse_json_number(const std::string& line, std::size_t& index) {
    skip_spaces(line, index);
    const std::size_t start = index;
    if (index < line.size() && line[index] == '-') {
        ++index;
    }
    while (index < line.size() &&
           std::isdigit(static_cast<unsigned char>(line[index])) != 0) {
        ++index;
    }
    if (start == index || (line[start] == '-' && start + 1 == index)) {
        throw std::invalid_argument("invalid JSON number");
    }
    return std::stoll(line.substr(start, index - start));
}

JsonValue parse_json_value(const std::string& line, std::size_t& index) {
    skip_spaces(line, index);
    if (index >= line.size()) {
        throw std::invalid_argument("missing JSON value");
    }
    if (line[index] == '"') {
        return JsonValue{JsonKind::String, parse_json_string(line, index), 0};
    }
    if (line.compare(index, 4, "null") == 0) {
        index += 4;
        return JsonValue{JsonKind::Null, "", 0};
    }
    return JsonValue{JsonKind::Number, "", parse_json_number(line, index)};
}

std::map<std::string, JsonValue> parse_json_object(const std::string& line) {
    std::size_t index = 0;
    std::map<std::string, JsonValue> values;
    expect_char(line, index, '{');

    skip_spaces(line, index);
    if (index < line.size() && line[index] == '}') {
        ++index;
        return values;
    }

    while (index < line.size()) {
        std::string key = parse_json_string(line, index);
        expect_char(line, index, ':');
        values.emplace(std::move(key), parse_json_value(line, index));

        skip_spaces(line, index);
        if (index < line.size() && line[index] == ',') {
            ++index;
            continue;
        }
        if (index < line.size() && line[index] == '}') {
            ++index;
            skip_spaces(line, index);
            if (index != line.size()) {
                throw std::invalid_argument("trailing JSONL content");
            }
            return values;
        }
        throw std::invalid_argument("invalid JSON object separator");
    }

    throw std::invalid_argument("unterminated JSON object");
}

const JsonValue& require_value(const std::map<std::string, JsonValue>& object,
                               const std::string& key) {
    const auto it = object.find(key);
    if (it == object.end()) {
        throw std::invalid_argument("missing JSONL segment field: " + key);
    }
    return it->second;
}

std::string require_string(const std::map<std::string, JsonValue>& object,
                           const std::string& key) {
    const JsonValue& value = require_value(object, key);
    if (value.kind != JsonKind::String) {
        throw std::invalid_argument("JSONL field must be string: " + key);
    }
    return value.text;
}

std::optional<std::string> optional_string(const std::map<std::string, JsonValue>& object,
                                           const std::string& key) {
    const JsonValue& value = require_value(object, key);
    if (value.kind == JsonKind::Null) {
        return std::nullopt;
    }
    if (value.kind != JsonKind::String) {
        throw std::invalid_argument("JSONL field must be string or null: " + key);
    }
    return value.text;
}

std::int64_t require_number(const std::map<std::string, JsonValue>& object,
                            const std::string& key) {
    const JsonValue& value = require_value(object, key);
    if (value.kind != JsonKind::Number) {
        throw std::invalid_argument("JSONL field must be number: " + key);
    }
    return value.number;
}

JsonlSegment parse_segment_line(const std::string& line) {
    const auto object = parse_json_object(line);
    JsonlSegment segment;
    segment.id = require_string(object, "id");
    segment.start_ms = require_number(object, "start_ms");
    segment.end_ms = require_number(object, "end_ms");
    segment.speaker = optional_string(object, "speaker");
    segment.source_lang = require_string(object, "source_lang");
    segment.source_text = require_string(object, "source_text");
    segment.target_lang = require_string(object, "target_lang");
    segment.target_text = require_string(object, "target_text");
    segment.asr_backend = require_string(object, "asr_backend");
    segment.translator_backend = require_string(object, "translator_backend");
    segment.attempt = static_cast<int>(require_number(object, "attempt"));
    return segment;
}

}  // namespace

std::string render_segment_jsonl_line(const JsonlSegment& segment) {
    std::ostringstream out;
    out << "{"
        << "\"id\":\"" << escape_json_string(segment.id) << "\","
        << "\"start_ms\":" << segment.start_ms << ","
        << "\"end_ms\":" << segment.end_ms << ",";

    if (segment.speaker.has_value()) {
        out << "\"speaker\":\"" << escape_json_string(*segment.speaker) << "\",";
    } else {
        out << "\"speaker\":null,";
    }

    out << "\"source_lang\":\"" << escape_json_string(segment.source_lang) << "\","
        << "\"source_text\":\"" << escape_json_string(segment.source_text) << "\","
        << "\"target_lang\":\"" << escape_json_string(segment.target_lang) << "\","
        << "\"target_text\":\"" << escape_json_string(segment.target_text) << "\","
        << "\"asr_backend\":\"" << escape_json_string(segment.asr_backend) << "\","
        << "\"translator_backend\":\"" << escape_json_string(segment.translator_backend) << "\","
        << "\"attempt\":" << segment.attempt
        << "}";
    return out.str();
}

void write_segments_jsonl(const std::filesystem::path& path,
                          const std::vector<JsonlSegment>& segments) {
    std::ostringstream body;
    for (const JsonlSegment& segment : segments) {
        body << render_segment_jsonl_line(segment) << "\n";
    }
    atomic_write_text(path, body.str());
}

std::vector<JsonlSegment> read_segments_jsonl(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::invalid_argument("cannot read JSONL segments: " + path.string());
    }

    std::vector<JsonlSegment> segments;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) {
            segments.push_back(parse_segment_line(line));
        }
    }
    return segments;
}

}  // namespace vt
