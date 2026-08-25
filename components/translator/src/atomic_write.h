#pragma once

#include <filesystem>
#include <string>

namespace vt {

void atomic_write_text(const std::filesystem::path& target, const std::string& body);

void atomic_copy_file(const std::filesystem::path& source,
                      const std::filesystem::path& target);

bool atomic_write_text_if_absent(const std::filesystem::path& target,
                                 const std::string& body);

}  // namespace vt
