#include "path_plan.h"

#include <cerrno>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#include <sys/stat.h>
#include <unistd.h>

namespace vt {
namespace {

std::string to_lower_ascii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string slugify(const std::string& value) {
    std::string out;
    bool previous_dash = false;

    for (unsigned char ch : value) {
        if (std::isalnum(ch)) {
            out.push_back(static_cast<char>(ch));
            previous_dash = false;
            continue;
        }

        if (!previous_dash && !out.empty()) {
            out.push_back('-');
            previous_dash = true;
        }
    }

    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }

    if (out.empty()) {
        return "video";
    }

    constexpr std::size_t max_slug_length = 80;
    if (out.size() > max_slug_length) {
        out.resize(max_slug_length);
        while (!out.empty() && out.back() == '-') {
            out.pop_back();
        }
    }

    return out.empty() ? "video" : out;
}

std::filesystem::path sibling_with_suffix(const std::filesystem::path& input,
                                          const std::string& suffix) {
    return input.parent_path() / (input.stem().string() + suffix);
}

void add_hash_bytes(std::uint64_t& hash, const char* bytes, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        hash ^= static_cast<unsigned char>(bytes[index]);
        hash *= 1099511628211ull;
    }
}

std::string render_hash(std::uint64_t hash) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << hash;
    return out.str();
}

}  // namespace

std::string file_content_hash(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::invalid_argument("cannot read file for hashing: " + path.string());
    }

    std::uint64_t hash = 14695981039346656037ull;
    char buffer[64 * 1024];
    while (in) {
        in.read(buffer, sizeof(buffer));
        const std::streamsize count = in.gcount();
        add_hash_bytes(hash, buffer, static_cast<std::size_t>(count));
    }

    return render_hash(hash);
}

std::string file_content_hash(int descriptor) {
    struct stat info {};
    if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) {
        throw std::invalid_argument("cannot hash a non-regular input descriptor");
    }

    std::uint64_t hash = 14695981039346656037ull;
    char buffer[64 * 1024];
    off_t offset = 0;
    while (true) {
        const ssize_t count = ::pread(descriptor, buffer, sizeof(buffer), offset);
        if (count > 0) {
            add_hash_bytes(hash, buffer, static_cast<std::size_t>(count));
            offset += count;
            continue;
        }
        if (count == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        throw std::invalid_argument(
            "cannot read input descriptor for hashing: " +
            std::string(std::strerror(errno)));
    }
    return render_hash(hash);
}

PathPlan create_path_plan(const std::filesystem::path& input_path,
                          const std::filesystem::path& workspace_root,
                          int input_file_descriptor) {
    if (input_file_descriptor < 0 &&
        (!std::filesystem::exists(input_path) ||
         !std::filesystem::is_regular_file(input_path))) {
        throw std::invalid_argument("input mp4 does not exist: " + input_path.string());
    }
    if (input_file_descriptor >= 0) {
        struct stat info {};
        if (::fstat(input_file_descriptor, &info) != 0 ||
            !S_ISREG(info.st_mode)) {
            throw std::invalid_argument(
                "input descriptor is not a regular file: " + input_path.string());
        }
    }

    const std::string extension = to_lower_ascii(input_path.extension().string());
    if (extension != ".mp4") {
        throw std::invalid_argument("input must be an .mp4 file: " + input_path.string());
    }

    PathPlan plan;
    plan.input_path = input_path;
    plan.zh_srt_path = sibling_with_suffix(input_path, ".srt");
    plan.ja_srt_path = sibling_with_suffix(input_path, ".ja.srt");
    plan.slug = slugify(input_path.stem().string());
    plan.content_hash = input_file_descriptor >= 0
                            ? file_content_hash(input_file_descriptor)
                            : file_content_hash(input_path);
    plan.workspace_dir = workspace_root / (plan.slug + "-" + plan.content_hash);
    plan.job_db_path = plan.workspace_dir / "job.sqlite";
    return plan;
}

}  // namespace vt
