#include "utf8.h"

namespace vt {
namespace {

bool is_continuation(unsigned char ch) {
    return (ch & 0xc0) == 0x80;
}

void append_replacement(std::string& out) {
    out.append("\xef\xbf\xbd", 3);
}

}  // namespace

std::string replace_invalid_utf8(const std::string& value) {
    std::string out;
    out.reserve(value.size());

    for (std::size_t index = 0; index < value.size();) {
        const unsigned char ch = static_cast<unsigned char>(value[index]);
        if (ch < 0x80) {
            out.push_back(static_cast<char>(ch));
            ++index;
            continue;
        }

        std::size_t length = 0;
        bool valid = false;
        if (ch >= 0xc2 && ch <= 0xdf) {
            length = 2;
            if (index + length <= value.size()) {
                const unsigned char b1 = static_cast<unsigned char>(value[index + 1]);
                valid = is_continuation(b1);
            }
        } else if (ch >= 0xe0 && ch <= 0xef) {
            length = 3;
            if (index + length <= value.size()) {
                const unsigned char b1 = static_cast<unsigned char>(value[index + 1]);
                const unsigned char b2 = static_cast<unsigned char>(value[index + 2]);
                if (ch == 0xe0) {
                    valid = b1 >= 0xa0 && b1 <= 0xbf && is_continuation(b2);
                } else if (ch == 0xed) {
                    valid = b1 >= 0x80 && b1 <= 0x9f && is_continuation(b2);
                } else {
                    valid = is_continuation(b1) && is_continuation(b2);
                }
            }
        } else if (ch >= 0xf0 && ch <= 0xf4) {
            length = 4;
            if (index + length <= value.size()) {
                const unsigned char b1 = static_cast<unsigned char>(value[index + 1]);
                const unsigned char b2 = static_cast<unsigned char>(value[index + 2]);
                const unsigned char b3 = static_cast<unsigned char>(value[index + 3]);
                if (ch == 0xf0) {
                    valid = b1 >= 0x90 && b1 <= 0xbf && is_continuation(b2) &&
                            is_continuation(b3);
                } else if (ch == 0xf4) {
                    valid = b1 >= 0x80 && b1 <= 0x8f && is_continuation(b2) &&
                            is_continuation(b3);
                } else {
                    valid = is_continuation(b1) && is_continuation(b2) &&
                            is_continuation(b3);
                }
            }
        }

        if (length > 0 && index + length > value.size()) {
            append_replacement(out);
            break;
        }
        if (valid) {
            out.append(value, index, length);
            index += length;
            continue;
        }

        append_replacement(out);
        ++index;
    }

    return out;
}

}  // namespace vt
