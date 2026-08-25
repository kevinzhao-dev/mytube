#include "queue_containment.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace vt {
namespace {

namespace fs = std::filesystem;

[[noreturn]] void reject(const std::string& category,
                         const std::string& detail) {
    throw std::runtime_error("containment:" + category + ": " + detail);
}

fs::path canonical_or_reject(const fs::path& path,
                             const std::string& category,
                             const std::string& description) {
    try {
        return fs::canonical(path);
    } catch (const fs::filesystem_error&) {
        reject(category, "cannot resolve " + description);
    }
}

bool is_same_or_descendant(const fs::path& root, const fs::path& candidate) {
    auto root_part = root.begin();
    auto candidate_part = candidate.begin();
    while (root_part != root.end() && candidate_part != candidate.end()) {
        if (*root_part != *candidate_part) {
            return false;
        }
        ++root_part;
        ++candidate_part;
    }
    return root_part == root.end();
}

struct FilesystemIdentity {
    std::string device;
    std::string inode;
    mode_t mode = 0;
};

void close_if_open(int& descriptor) {
    if (descriptor >= 0) {
        (void)::close(descriptor);
        descriptor = -1;
    }
}

FilesystemIdentity descriptor_identity_or_reject(
    int descriptor,
    const std::string& category,
    const std::string& description) {
    struct stat info {};
    if (::fstat(descriptor, &info) != 0) {
        reject(category, "cannot stat " + description);
    }
    return FilesystemIdentity{
        std::to_string(static_cast<std::uintmax_t>(info.st_dev)),
        std::to_string(static_cast<std::uintmax_t>(info.st_ino)),
        info.st_mode,
    };
}

std::vector<std::string> normalized_components(const fs::path& path) {
    std::vector<std::string> out;
    for (const fs::path& part : path) {
        const std::string value = part.string();
        if (value.empty() || value == "/" || value == ".") {
            continue;
        }
        if (value == "..") {
            reject("invalid_contract", "a containment path contains parent traversal");
        }
        out.push_back(value);
    }
    return out;
}

int open_child_directory(int parent_descriptor,
                         const std::string& name,
                         const std::string& category,
                         const std::string& description) {
    const int descriptor = ::openat(
        parent_descriptor,
        name.c_str(),
        O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0) {
        reject(category, "cannot open " + description + " without following links");
    }
    return descriptor;
}

int open_absolute_directory_no_follow(
    const fs::path& path,
    const std::string& category,
    const std::string& description) {
    if (!path.is_absolute()) {
        reject("invalid_contract", description + " is not absolute");
    }
    int current = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (current < 0) {
        reject(category, "cannot open the filesystem root");
    }
    try {
        for (const std::string& component :
             normalized_components(path.lexically_normal().relative_path())) {
            const int next = open_child_directory(
                current, component, category, description);
            close_if_open(current);
            current = next;
        }
        return current;
    } catch (...) {
        close_if_open(current);
        throw;
    }
}

int open_relative_directory_no_follow(
    int root_descriptor,
    const std::vector<std::string>& components,
    const std::string& category,
    const std::string& description) {
    int current = ::fcntl(root_descriptor, F_DUPFD_CLOEXEC, 3);
    if (current < 0) {
        reject(category, "cannot duplicate " + description + " descriptor");
    }
    try {
        for (const std::string& component : components) {
            const int next = open_child_directory(
                current, component, category, description);
            close_if_open(current);
            current = next;
        }
        return current;
    } catch (...) {
        close_if_open(current);
        throw;
    }
}

int open_input_no_follow(int parent_descriptor,
                         const std::string& filename,
                         const QueueContainmentContract& contract) {
    const int descriptor = ::openat(
        parent_descriptor,
        filename.c_str(),
        O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (descriptor < 0) {
        reject("input_changed", "cannot open the captured input without following links");
    }
    try {
        const FilesystemIdentity identity = descriptor_identity_or_reject(
            descriptor, "input_changed", "the captured input descriptor");
        if (!S_ISREG(identity.mode) ||
            identity.device != contract.input_device ||
            identity.inode != contract.input_inode) {
            reject("input_changed", "the opened input identity no longer matches");
        }
        return descriptor;
    } catch (...) {
        int closing = descriptor;
        close_if_open(closing);
        throw;
    }
}

int open_verified_root(const QueueContainmentContract& contract) {
    int descriptor = open_absolute_directory_no_follow(
        contract.permitted_library_root,
        "library_root_changed",
        "the permitted library root");
    try {
        const FilesystemIdentity identity = descriptor_identity_or_reject(
            descriptor, "library_root_changed", "the permitted library root");
        if (!S_ISDIR(identity.mode) ||
            identity.device != contract.permitted_library_root_device ||
            identity.inode != contract.permitted_library_root_inode) {
            reject("library_root_changed",
                   "the opened library root identity no longer matches");
        }
        return descriptor;
    } catch (...) {
        close_if_open(descriptor);
        throw;
    }
}

void require_supported_contract(const QueueContainmentContract& contract) {
    if (!contract.complete() || contract.policy != kCanonicalContainmentPolicy) {
        reject("invalid_contract", "the persisted containment contract is invalid");
    }
}

struct RelativeInputPath {
    std::vector<std::string> parent_components;
    std::string filename;
};

RelativeInputPath relative_input_path_or_reject(
    const QueueContainmentContract& contract,
    const fs::path& canonical_input_path) {
    const fs::path root = fs::path(contract.permitted_library_root).lexically_normal();
    const fs::path input = canonical_input_path.lexically_normal();
    if (!root.is_absolute() || !input.is_absolute() ||
        !is_same_or_descendant(root, input) || input == root) {
        reject("input_outside_library",
               "the captured input is not below the permitted library root");
    }
    const fs::path relative = input.lexically_relative(root);
    std::vector<std::string> components = normalized_components(relative);
    if (components.empty()) {
        reject("input_changed", "the captured input filename is missing");
    }
    RelativeInputPath result;
    result.filename = components.back();
    components.pop_back();
    result.parent_components = std::move(components);
    return result;
}

void require_entry_name(const std::string& name) {
    if (name.empty() || name == "." || name == ".." ||
        name.find('/') != std::string::npos) {
        reject("invalid_contract", "a publication entry name is invalid");
    }
}

void close_descriptor(int descriptor) {
    if (descriptor >= 0) {
        (void)::close(descriptor);
    }
}

void copy_descriptor_to_entry(int source_descriptor,
                              int directory_descriptor,
                              const std::string& name) {
    const int target_descriptor = ::openat(
        directory_descriptor,
        name.c_str(),
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
        0600);
    if (target_descriptor < 0) {
        reject("input_changed",
               "cannot create the staged publication entry: " +
                   std::string(std::strerror(errno)));
    }

    try {
        char buffer[64 * 1024];
        off_t offset = 0;
        while (true) {
            const ssize_t count =
                ::pread(source_descriptor, buffer, sizeof(buffer), offset);
            if (count > 0) {
                ssize_t written = 0;
                while (written < count) {
                    const ssize_t result = ::write(
                        target_descriptor,
                        buffer + written,
                        static_cast<std::size_t>(count - written));
                    if (result > 0) {
                        written += result;
                        continue;
                    }
                    if (result < 0 && errno == EINTR) {
                        continue;
                    }
                    reject("input_changed",
                           "cannot write the staged publication entry");
                }
                offset += count;
                continue;
            }
            if (count == 0) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            reject("input_changed",
                   "cannot read the staged publication source");
        }
        if (::fsync(target_descriptor) != 0) {
            reject("input_changed", "cannot sync the staged publication entry");
        }
    } catch (...) {
        close_descriptor(target_descriptor);
        (void)::unlinkat(directory_descriptor, name.c_str(), 0);
        throw;
    }
    close_descriptor(target_descriptor);
}

FilesystemIdentity identity_or_reject(const fs::path& path,
                                      const std::string& category,
                                      const std::string& description) {
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) {
        reject(category, "cannot stat " + description);
    }
    return FilesystemIdentity{
        std::to_string(static_cast<std::uintmax_t>(info.st_dev)),
        std::to_string(static_cast<std::uintmax_t>(info.st_ino)),
        info.st_mode,
    };
}

}  // namespace

QueuePublicationAnchor::QueuePublicationAnchor(
    QueuePublicationAnchor&& other) noexcept
    : root_fd_(std::exchange(other.root_fd_, -1)),
      directory_fd_(std::exchange(other.directory_fd_, -1)),
      root_device_(other.root_device_),
      root_inode_(other.root_inode_),
      directory_device_(other.directory_device_),
      directory_inode_(other.directory_inode_) {}

QueuePublicationAnchor& QueuePublicationAnchor::operator=(
    QueuePublicationAnchor&& other) noexcept {
    if (this != &other) {
        close_if_open(root_fd_);
        close_if_open(directory_fd_);
        root_fd_ = std::exchange(other.root_fd_, -1);
        directory_fd_ = std::exchange(other.directory_fd_, -1);
        root_device_ = other.root_device_;
        root_inode_ = other.root_inode_;
        directory_device_ = other.directory_device_;
        directory_inode_ = other.directory_inode_;
    }
    return *this;
}

QueuePublicationAnchor::~QueuePublicationAnchor() {
    close_if_open(root_fd_);
    close_if_open(directory_fd_);
}

bool QueuePublicationAnchor::enabled() const {
    return directory_fd_ >= 0;
}

int QueuePublicationAnchor::directory_fd() const {
    return directory_fd_;
}

bool QueuePublicationAnchor::same_directory_as(
    const QueuePublicationAnchor& other) const {
    return enabled() && other.enabled() &&
           root_device_ == other.root_device_ &&
           root_inode_ == other.root_inode_ &&
           directory_device_ == other.directory_device_ &&
           directory_inode_ == other.directory_inode_;
}

QueuePublicationEntryKind QueuePublicationAnchor::classify_entry_no_follow(
    const std::string& name) const {
    require_entry_name(name);
    if (!enabled()) {
        reject("invalid_contract", "a strict publication anchor is required");
    }
    struct stat info {};
    if (::fstatat(directory_fd_, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISREG(info.st_mode)) {
            return QueuePublicationEntryKind::RegularFile;
        }
        reject("output_conflict",
               "the adjacent subtitle entry is not a regular file");
    }
    if (errno == ENOENT) {
        return QueuePublicationEntryKind::Missing;
    }
    reject("input_changed", "cannot inspect the adjacent publication entry");
}

void QueuePublicationAnchor::stage_file(
    const fs::path& source,
    const std::string& temporary_name) const {
    require_entry_name(temporary_name);
    if (!enabled()) {
        reject("invalid_contract", "a strict publication anchor is required");
    }
    const int source_descriptor = ::open(
        source.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (source_descriptor < 0) {
        throw std::runtime_error(
            "cannot open publication source: " + source.string());
    }
    try {
        const FilesystemIdentity source_identity = descriptor_identity_or_reject(
            source_descriptor, "input_changed", "the publication source");
        if (!S_ISREG(source_identity.mode)) {
            throw std::runtime_error(
                "publication source is not a regular file: " + source.string());
        }

        if (::unlinkat(directory_fd_, temporary_name.c_str(), 0) != 0 &&
            errno != ENOENT) {
            reject("input_changed", "cannot reset the staged publication entry");
        }

        bool linked_pinned_source = false;
        if (::linkat(
                AT_FDCWD,
                source.c_str(),
                directory_fd_,
                temporary_name.c_str(),
                0) == 0) {
            struct stat linked_info {};
            if (::fstatat(
                    directory_fd_,
                    temporary_name.c_str(),
                    &linked_info,
                    AT_SYMLINK_NOFOLLOW) == 0 &&
                source_identity.device ==
                    std::to_string(static_cast<std::uintmax_t>(linked_info.st_dev)) &&
                source_identity.inode ==
                    std::to_string(static_cast<std::uintmax_t>(linked_info.st_ino)) &&
                S_ISREG(linked_info.st_mode)) {
                linked_pinned_source = true;
            } else {
                (void)::unlinkat(directory_fd_, temporary_name.c_str(), 0);
            }
        }
        if (!linked_pinned_source) {
            copy_descriptor_to_entry(
                source_descriptor, directory_fd_, temporary_name);
        }
    } catch (...) {
        close_descriptor(source_descriptor);
        throw;
    }
    close_descriptor(source_descriptor);
}

void QueuePublicationAnchor::remove_entry(const std::string& name) const {
    require_entry_name(name);
    if (!enabled()) {
        reject("invalid_contract", "a strict publication anchor is required");
    }
    if (::unlinkat(directory_fd_, name.c_str(), 0) != 0 && errno != ENOENT) {
        reject("input_changed", "cannot remove the staged publication entry");
    }
}

void QueuePublicationAnchor::replace_entry(
    const std::string& temporary_name,
    const std::string& target_name) const {
    require_entry_name(temporary_name);
    require_entry_name(target_name);
    if (!enabled()) {
        reject("invalid_contract", "a strict publication anchor is required");
    }
    if (::renameat(
            directory_fd_,
            temporary_name.c_str(),
            directory_fd_,
            target_name.c_str()) != 0) {
        reject("input_changed", "cannot install the staged publication entry");
    }
}

QueuePublicationInstallOutcome QueuePublicationAnchor::install_entry_if_absent(
    const std::string& temporary_name,
    const std::string& target_name) const {
    require_entry_name(temporary_name);
    require_entry_name(target_name);
    if (!enabled()) {
        reject("invalid_contract", "a strict publication anchor is required");
    }
    if (::linkat(
            directory_fd_,
            temporary_name.c_str(),
            directory_fd_,
            target_name.c_str(),
            0) == 0) {
        return QueuePublicationInstallOutcome::Installed;
    }
    if (errno == EEXIST) {
        if (classify_entry_no_follow(target_name) ==
            QueuePublicationEntryKind::RegularFile) {
            return QueuePublicationInstallOutcome::ExistingRegularFile;
        }
        reject("output_conflict",
               "the adjacent subtitle entry changed during publication");
    }
    reject("input_changed", "cannot install the subtitle without overwrite");
}

QueueContainmentHandle::QueueContainmentHandle(
    QueueContainmentHandle&& other) noexcept
    : input_fd_(std::exchange(other.input_fd_, -1)),
      contract_(std::move(other.contract_)),
      input_parent_components_(std::move(other.input_parent_components_)),
      input_filename_(std::move(other.input_filename_)) {}

QueueContainmentHandle& QueueContainmentHandle::operator=(
    QueueContainmentHandle&& other) noexcept {
    if (this != &other) {
        close_if_open(input_fd_);
        input_fd_ = std::exchange(other.input_fd_, -1);
        contract_ = std::move(other.contract_);
        input_parent_components_ = std::move(other.input_parent_components_);
        input_filename_ = std::move(other.input_filename_);
    }
    return *this;
}

QueueContainmentHandle::~QueueContainmentHandle() {
    close_if_open(input_fd_);
}

bool QueueContainmentHandle::enabled() const {
    return input_fd_ >= 0;
}

int QueueContainmentHandle::input_fd() const {
    return input_fd_;
}

QueuePublicationAnchor QueueContainmentHandle::open_publication_anchor() const {
    QueuePublicationAnchor anchor;
    if (!enabled()) {
        return anchor;
    }

    anchor.root_fd_ = open_verified_root(contract_);
    try {
        anchor.directory_fd_ = open_relative_directory_no_follow(
            anchor.root_fd_,
            input_parent_components_,
            "input_outside_library",
            "the input parent below the permitted root");
        int current_input = open_input_no_follow(
            anchor.directory_fd_, input_filename_, contract_);
        close_if_open(current_input);

        const FilesystemIdentity root_identity = descriptor_identity_or_reject(
            anchor.root_fd_, "library_root_changed", "the publication root");
        const FilesystemIdentity directory_identity = descriptor_identity_or_reject(
            anchor.directory_fd_, "input_changed", "the publication directory");
        anchor.root_device_ = static_cast<std::uintmax_t>(
            std::stoull(root_identity.device));
        anchor.root_inode_ = static_cast<std::uintmax_t>(
            std::stoull(root_identity.inode));
        anchor.directory_device_ = static_cast<std::uintmax_t>(
            std::stoull(directory_identity.device));
        anchor.directory_inode_ = static_cast<std::uintmax_t>(
            std::stoull(directory_identity.inode));
        return anchor;
    } catch (...) {
        close_if_open(anchor.root_fd_);
        close_if_open(anchor.directory_fd_);
        throw;
    }
}

QueueContainmentHandle open_queue_containment_handle(
    const QueueContainmentContract& contract,
    const fs::path& canonical_input_path) {
    QueueContainmentHandle handle;
    if (!contract.enabled()) {
        return handle;
    }
    require_supported_contract(contract);
    RelativeInputPath relative =
        relative_input_path_or_reject(contract, canonical_input_path);

    int root_descriptor = open_verified_root(contract);
    int parent_descriptor = -1;
    try {
        parent_descriptor = open_relative_directory_no_follow(
            root_descriptor,
            relative.parent_components,
            "input_outside_library",
            "the input parent below the permitted root");
        handle.input_fd_ = open_input_no_follow(
            parent_descriptor, relative.filename, contract);
        handle.contract_ = contract;
        handle.input_parent_components_ = std::move(relative.parent_components);
        handle.input_filename_ = std::move(relative.filename);
        close_if_open(parent_descriptor);
        close_if_open(root_descriptor);
        return handle;
    } catch (...) {
        close_if_open(parent_descriptor);
        close_if_open(root_descriptor);
        throw;
    }
}

QueueContainmentHandle open_validated_queue_containment_handle(
    const QueueContainmentContract& contract,
    const fs::path& canonical_input_path,
    const std::function<void()>& after_validation_before_open) {
    validate_queue_containment(contract, canonical_input_path);
    if (after_validation_before_open) {
        after_validation_before_open();
    }
    return open_queue_containment_handle(contract, canonical_input_path);
}

QueuePublicationAnchor open_queue_publication_anchor_for_commit(
    const QueueContainmentHandle& handle,
    const QueueContainmentContract& contract,
    const fs::path& canonical_input_path,
    const QueuePublicationAnchor& staged_anchor,
    const std::function<void()>& after_validation_before_open) {
    validate_queue_containment(contract, canonical_input_path);
    if (after_validation_before_open) {
        after_validation_before_open();
    }
    if (!handle.enabled()) {
        return QueuePublicationAnchor{};
    }
    QueuePublicationAnchor fresh_anchor = handle.open_publication_anchor();
    if (!fresh_anchor.same_directory_as(staged_anchor)) {
        reject("input_changed",
               "the publication directory changed after staging");
    }
    return fresh_anchor;
}

void validate_queue_containment(
    const QueueContainmentContract& contract,
    const fs::path& canonical_input_path) {
    if (!contract.enabled()) {
        return;
    }
    if (!contract.complete() ||
        contract.policy != kCanonicalContainmentPolicy) {
        reject("invalid_contract", "the persisted containment contract is invalid");
    }

    const fs::path expected_root =
        fs::path(contract.permitted_library_root).lexically_normal();
    const fs::path resolved_root = canonical_or_reject(
        expected_root, "library_root_changed", "the permitted library root");
    if (resolved_root != expected_root) {
        reject("library_root_changed",
               "the permitted library root no longer resolves to its captured path");
    }

    const FilesystemIdentity root_identity = identity_or_reject(
        resolved_root, "library_root_changed", "the permitted library root");
    if (!S_ISDIR(root_identity.mode) ||
        root_identity.device != contract.permitted_library_root_device ||
        root_identity.inode != contract.permitted_library_root_inode) {
        reject("library_root_changed",
               "the permitted library root identity no longer matches");
    }

    const fs::path resolved_logical_input = canonical_or_reject(
        contract.logical_input_path, "input_changed", "the logical input path");
    const fs::path resolved_execution_input = canonical_or_reject(
        canonical_input_path, "input_changed", "the canonical input path");
    if (!is_same_or_descendant(resolved_root, resolved_logical_input) ||
        !is_same_or_descendant(resolved_root, resolved_execution_input)) {
        reject("input_outside_library",
               "the input no longer resolves inside the permitted library root");
    }

    const fs::path expected_input = canonical_input_path.lexically_normal();
    if (resolved_logical_input != expected_input ||
        resolved_execution_input != expected_input) {
        reject("input_changed",
               "the input no longer resolves to its captured canonical path");
    }

    const FilesystemIdentity input_identity = identity_or_reject(
        resolved_execution_input, "input_changed", "the input file");
    if (!S_ISREG(input_identity.mode) ||
        input_identity.device != contract.input_device ||
        input_identity.inode != contract.input_inode) {
        reject("input_changed", "the input file identity no longer matches");
    }
}

}  // namespace vt
