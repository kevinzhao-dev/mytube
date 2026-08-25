#pragma once

#include <filesystem>
#include <string>

namespace vt {

struct PathPlan {
    std::filesystem::path input_path;
    std::filesystem::path zh_srt_path;
    std::filesystem::path ja_srt_path;
    std::filesystem::path workspace_dir;
    std::filesystem::path job_db_path;
    std::string slug;
    std::string content_hash;
};

std::string file_content_hash(const std::filesystem::path& path);
std::string file_content_hash(int descriptor);

PathPlan create_path_plan(const std::filesystem::path& input_path,
                          const std::filesystem::path& workspace_root,
                          int input_file_descriptor = -1);

}  // namespace vt
