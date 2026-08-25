#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace vt {

inline constexpr const char* kCanonicalContainmentPolicy = "canonical-v1";

struct QueueContainmentContract {
    std::string policy;
    std::string logical_input_path;
    std::string permitted_library_root;
    std::string permitted_library_root_device;
    std::string permitted_library_root_inode;
    std::string input_device;
    std::string input_inode;

    bool enabled() const {
        return !policy.empty();
    }

    bool complete() const {
        return enabled() &&
               !logical_input_path.empty() &&
               !permitted_library_root.empty() &&
               !permitted_library_root_device.empty() &&
               !permitted_library_root_inode.empty() &&
               !input_device.empty() &&
               !input_inode.empty();
    }
};

enum class QueuePublicationEntryKind {
    Missing,
    RegularFile,
};

enum class QueuePublicationInstallOutcome {
    Installed,
    ExistingRegularFile,
};

// Re-resolves and verifies a strict queue job at an execution boundary. Jobs
// without a policy intentionally retain the legacy path-based behavior.
void validate_queue_containment(
    const QueueContainmentContract& contract,
    const std::filesystem::path& canonical_input_path);

class QueuePublicationAnchor {
public:
    QueuePublicationAnchor() = default;
    QueuePublicationAnchor(const QueuePublicationAnchor&) = delete;
    QueuePublicationAnchor& operator=(const QueuePublicationAnchor&) = delete;
    QueuePublicationAnchor(QueuePublicationAnchor&& other) noexcept;
    QueuePublicationAnchor& operator=(QueuePublicationAnchor&& other) noexcept;
    ~QueuePublicationAnchor();

    bool enabled() const;
    int directory_fd() const;
    bool same_directory_as(const QueuePublicationAnchor& other) const;
    QueuePublicationEntryKind classify_entry_no_follow(
        const std::string& name) const;
    void stage_file(const std::filesystem::path& source,
                    const std::string& temporary_name) const;
    void remove_entry(const std::string& name) const;
    void replace_entry(const std::string& temporary_name,
                       const std::string& target_name) const;
    QueuePublicationInstallOutcome install_entry_if_absent(
        const std::string& temporary_name,
        const std::string& target_name) const;

private:
    friend class QueueContainmentHandle;

    int root_fd_ = -1;
    int directory_fd_ = -1;
    std::uintmax_t root_device_ = 0;
    std::uintmax_t root_inode_ = 0;
    std::uintmax_t directory_device_ = 0;
    std::uintmax_t directory_inode_ = 0;
};

class QueueContainmentHandle {
public:
    QueueContainmentHandle() = default;
    QueueContainmentHandle(const QueueContainmentHandle&) = delete;
    QueueContainmentHandle& operator=(const QueueContainmentHandle&) = delete;
    QueueContainmentHandle(QueueContainmentHandle&& other) noexcept;
    QueueContainmentHandle& operator=(QueueContainmentHandle&& other) noexcept;
    ~QueueContainmentHandle();

    bool enabled() const;
    int input_fd() const;
    QueuePublicationAnchor open_publication_anchor() const;

private:
    friend QueueContainmentHandle open_queue_containment_handle(
        const QueueContainmentContract& contract,
        const std::filesystem::path& canonical_input_path);

    int input_fd_ = -1;
    QueueContainmentContract contract_;
    std::vector<std::string> input_parent_components_;
    std::string input_filename_;
};

// Pins the already-validated strict input through root-relative, no-follow
// descriptor traversal. Call validate_queue_containment immediately before it.
QueueContainmentHandle open_queue_containment_handle(
    const QueueContainmentContract& contract,
    const std::filesystem::path& canonical_input_path);

// Production validate-to-open sequence. The optional boundary callback exists
// so filesystem race tests can mutate state at the exact internal barrier.
QueueContainmentHandle open_validated_queue_containment_handle(
    const QueueContainmentContract& contract,
    const std::filesystem::path& canonical_input_path,
    const std::function<void()>& after_validation_before_open = {});

// Production final publication fence. It revalidates, crosses the optional
// race-test barrier, reopens the target parent, and requires staging identity.
QueuePublicationAnchor open_queue_publication_anchor_for_commit(
    const QueueContainmentHandle& handle,
    const QueueContainmentContract& contract,
    const std::filesystem::path& canonical_input_path,
    const QueuePublicationAnchor& staged_anchor,
    const std::function<void()>& after_validation_before_open = {});

}  // namespace vt
