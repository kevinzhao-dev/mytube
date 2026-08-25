#include "atomic_write.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <vector>

#include <unistd.h>

namespace vt {
namespace {

void remove_ignoring_errors(const std::filesystem::path& path) noexcept {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

}  // namespace

void atomic_write_text(const std::filesystem::path& target, const std::string& body) {
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    const std::filesystem::path temporary = target.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("cannot open temporary file for write: " + temporary.string());
        }
        out << body;
        if (!out) {
            throw std::runtime_error("cannot write temporary file: " + temporary.string());
        }
    }

    std::filesystem::rename(temporary, target);
}

void atomic_copy_file(const std::filesystem::path& source,
                      const std::filesystem::path& target) {
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    const std::filesystem::path temporary_parent = parent.empty() ? "." : parent;
    const std::string temporary_template =
        (temporary_parent / (target.filename().string() + ".tmp.XXXXXX")).string();
    std::vector<char> temporary_buffer(
        temporary_template.begin(), temporary_template.end());
    temporary_buffer.push_back('\0');

    int descriptor = ::mkstemp(temporary_buffer.data());
    if (descriptor < 0) {
        throw std::system_error(
            errno,
            std::generic_category(),
            "cannot create temporary file for " + target.string());
    }
    const std::filesystem::path temporary(temporary_buffer.data());
    if (::close(descriptor) != 0) {
        const int close_error = errno;
        remove_ignoring_errors(temporary);
        throw std::system_error(
            close_error,
            std::generic_category(),
            "cannot close temporary file: " + temporary.string());
    }

    try {
        std::filesystem::copy_file(
            source,
            temporary,
            std::filesystem::copy_options::overwrite_existing);
        std::filesystem::rename(temporary, target);
    } catch (...) {
        remove_ignoring_errors(temporary);
        throw;
    }
}

bool atomic_write_text_if_absent(const std::filesystem::path& target,
                                 const std::string& body) {
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    const std::filesystem::path temporary_parent = parent.empty() ? "." : parent;
    const std::string temporary_template =
        (temporary_parent / (target.filename().string() + ".tmp.XXXXXX")).string();
    std::vector<char> temporary_buffer(
        temporary_template.begin(), temporary_template.end());
    temporary_buffer.push_back('\0');

    int descriptor = ::mkstemp(temporary_buffer.data());
    if (descriptor < 0) {
        throw std::system_error(
            errno,
            std::generic_category(),
            "cannot create temporary file for " + target.string());
    }
    const std::filesystem::path temporary(temporary_buffer.data());

    try {
        std::size_t written = 0;
        while (written < body.size()) {
            const ssize_t result =
                ::write(descriptor, body.data() + written, body.size() - written);
            if (result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::system_error(
                    errno,
                    std::generic_category(),
                    "cannot write temporary file: " + temporary.string());
            }
            if (result == 0) {
                throw std::runtime_error(
                    "zero-byte write to temporary file: " + temporary.string());
            }
            written += static_cast<std::size_t>(result);
        }
        if (::close(descriptor) != 0) {
            const int close_error = errno;
            descriptor = -1;
            throw std::system_error(
                close_error,
                std::generic_category(),
                "cannot close temporary file: " + temporary.string());
        }
        descriptor = -1;

        if (::link(temporary.c_str(), target.c_str()) == 0) {
            remove_ignoring_errors(temporary);
            return true;
        }

        const int link_error = errno;
        remove_ignoring_errors(temporary);
        if (link_error == EEXIST) {
            return false;
        }
        throw std::system_error(
            link_error,
            std::generic_category(),
            "cannot commit file without overwrite: " + target.string());
    } catch (...) {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
        remove_ignoring_errors(temporary);
        throw;
    }
}

}  // namespace vt
