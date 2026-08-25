#include "process_runner.h"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;

const pid_t test_process_id = ::getpid();
std::atomic<bool> trap_child_allocations{false};
std::mutex child_allocation_mutex;

void* allocate_for_test(std::size_t size) {
    if (trap_child_allocations.load() && ::getpid() != test_process_id) {
        child_allocation_mutex.lock();
        child_allocation_mutex.unlock();
    }
    if (void* memory = std::malloc(size)) {
        return memory;
    }
    throw std::bad_alloc();
}

}  // namespace

void* operator new(std::size_t size) {
    return allocate_for_test(size);
}

void* operator new[](std::size_t size) {
    return allocate_for_test(size);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

namespace {

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

pid_t read_pid_file(const fs::path& path) {
    std::ifstream input(path);
    pid_t pid = -1;
    input >> pid;
    return pid;
}

struct CancellationObservation {
    bool cancelled = false;
    bool watchdog_killed_process = false;
    std::chrono::milliseconds elapsed{0};
};

CancellationObservation observe_bounded_cancellation(const vt::CommandSpec& command,
                                                      const fs::path& pid_file) {
    std::error_code ignored;
    fs::remove(pid_file, ignored);
    const auto started = std::chrono::steady_clock::now();
    std::atomic<bool> watchdog_killed{false};
    std::thread watchdog([&] {
        pid_t watched_pid = -1;
        while (std::chrono::steady_clock::now() - started <
               std::chrono::seconds(1)) {
            watched_pid = read_pid_file(pid_file);
            if (watched_pid > 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (watched_pid <= 0) {
            return;
        }
        while (std::chrono::steady_clock::now() - started <
               std::chrono::milliseconds(2500)) {
            if (::kill(watched_pid, 0) != 0 && errno == ESRCH) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (::kill(watched_pid, SIGKILL) == 0) {
            watchdog_killed.store(true);
        }
    });

    CancellationObservation observation;
    try {
        (void)vt::run_process(command, [&] {
            return fs::exists(pid_file) &&
                   std::chrono::steady_clock::now() - started >=
                       std::chrono::milliseconds(100);
        });
    } catch (const std::runtime_error& error) {
        observation.cancelled = std::string(error.what()) == "process cancelled";
    }
    watchdog.join();
    observation.watchdog_killed_process = watchdog_killed.load();
    observation.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    fs::remove(pid_file, ignored);
    return observation;
}

void test_captures_stdout_and_preserves_arg_spaces() {
    vt::CommandSpec command;
    command.executable = "/bin/echo";
    command.args = {"hello world"};

    vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0, "echo should exit successfully");
    expect(result.stdout_text == "hello world\n", "stdout should preserve spaced argument");
    expect(result.stderr_text.empty(), "stderr should be empty");
}

void test_captures_stderr_and_nonzero_exit() {
    vt::CommandSpec command;
    command.executable = "/bin/sh";
    command.args = {"-c", "printf 'bad news' >&2; exit 7"};

    vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 7, "exit code should be preserved");
    expect(result.stdout_text.empty(), "stdout should be empty");
    expect(result.stderr_text == "bad news", "stderr should be captured");
}

void test_missing_executable_returns_127() {
    vt::CommandSpec command;
    command.executable = "/definitely/missing/video-translator-command";

    vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 127, "missing executable should exit 127");
    expect(result.stderr_text.find("exec failed") != std::string::npos,
           "missing executable should explain exec failure");
}

void test_executable_can_be_resolved_from_path() {
    vt::CommandSpec command;
    command.executable = "echo";
    command.args = {"path lookup"};

    vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0, "PATH executable should exit successfully");
    expect(result.stdout_text == "path lookup\n", "PATH executable stdout should be captured");
}

void test_supplies_a_pinned_descriptor_as_child_stdin() {
    const fs::path input =
        fs::temp_directory_path() / "video_translator_pinned_stdin.txt";
    {
        std::ofstream output(input, std::ios::binary);
        output << "descriptor bytes";
    }
    const int input_fd = ::open(input.c_str(), O_RDONLY | O_CLOEXEC);
    expect(input_fd >= 0, "test input descriptor should open");

    vt::CommandSpec command;
    command.executable = "/bin/cat";
    command.stdin_fd = input_fd;
    const vt::ProcessResult result = vt::run_process(command);
    (void)::close(input_fd);
    std::error_code ignored;
    fs::remove(input, ignored);

    expect(result.exit_code == 0, "cat should read the supplied descriptor");
    expect(result.stdout_text == "descriptor bytes",
           "the supplied descriptor should become child stdin");
}

void test_launch_does_not_allocate_in_a_multithreaded_child() {
    std::promise<void> mutex_locked;
    std::atomic<bool> release_mutex{false};
    std::thread lock_owner([&] {
        std::lock_guard<std::mutex> lock(child_allocation_mutex);
        mutex_locked.set_value();
        while (!release_mutex.load()) {
            std::this_thread::yield();
        }
    });
    mutex_locked.get_future().wait();

    vt::CommandSpec command;
    command.executable = "/usr/bin/true";
    const auto cancellation_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    std::optional<vt::ProcessResult> result;
    std::string error;
    trap_child_allocations.store(true);
    try {
        result = vt::run_process(command, [&] {
            return std::chrono::steady_clock::now() >= cancellation_deadline;
        });
    } catch (const std::exception& launch_error) {
        error = launch_error.what();
    }
    trap_child_allocations.store(false);
    release_mutex.store(true);
    lock_owner.join();

    expect(error.empty(),
           "multithreaded process launch must not run allocation-prone code after fork: " +
               error);
    expect(result.has_value() && result->exit_code == 0,
           "multithreaded process launch should execute the requested command");
}

void test_cancellation_reaps_child_that_closed_its_pipes_and_ignores_term() {
    const fs::path pid_file =
        fs::temp_directory_path() / "video_translator_closed_pipe_child.pid";
    vt::CommandSpec command;
    command.executable = "/bin/sh";
    command.args = {
        "-c",
        "printf '%s' \"$$\" > \"$1\"; exec >/dev/null 2>/dev/null; "
        "trap '' TERM; while :; do :; done",
        "closed-pipe-child",
        pid_file.string(),
    };

    const CancellationObservation observation =
        observe_bounded_cancellation(command, pid_file);
    expect(observation.cancelled,
           "closed-pipe TERM-ignoring child should report cancellation");
    expect(!observation.watchdog_killed_process,
           "process runner should kill a closed-pipe TERM-ignoring child before watchdog");
    expect(observation.elapsed < std::chrono::milliseconds(2000),
           "closed-pipe cancellation should remain bounded");
}

void test_cancellation_terminates_term_ignoring_descendant() {
    const fs::path pid_file =
        fs::temp_directory_path() / "video_translator_descendant.pid";
    vt::CommandSpec command;
    command.executable = "/bin/sh";
    command.args = {
        "-c",
        "/bin/sh -c \"trap '' TERM; while :; do :; done\" & "
        "printf '%s' \"$!\" > \"$1\"; wait",
        "descendant-parent",
        pid_file.string(),
    };

    const CancellationObservation observation =
        observe_bounded_cancellation(command, pid_file);
    expect(observation.cancelled,
           "TERM-ignoring descendant should report cancellation");
    expect(!observation.watchdog_killed_process,
           "process runner should kill the descendant process group before watchdog");
    expect(observation.elapsed < std::chrono::milliseconds(2000),
           "descendant cancellation should remain bounded");
}

void test_cancellation_kills_group_after_leader_and_pipes_exit() {
    const fs::path pid_file =
        fs::temp_directory_path() / "video_translator_orphan_candidate.pid";
    vt::CommandSpec command;
    command.executable = "/bin/sh";
    command.args = {
        "-c",
        "/bin/sh -c \"exec >/dev/null 2>/dev/null; trap '' TERM; "
        "while :; do :; done\" & "
        "printf '%s' \"$!\" > \"$1\"; exec >/dev/null 2>/dev/null; "
        "trap 'exit 0' TERM; while :; do :; done",
        "exiting-group-leader",
        pid_file.string(),
    };

    const CancellationObservation observation =
        observe_bounded_cancellation(command, pid_file);
    expect(observation.cancelled,
           "exiting group leader should still report cancellation");
    expect(!observation.watchdog_killed_process,
           "process runner should kill the remaining group after leader and pipes exit");
    expect(observation.elapsed < std::chrono::milliseconds(2000),
           "post-leader process-group cancellation should remain bounded");
}

}  // namespace

int main() {
    try {
        test_captures_stdout_and_preserves_arg_spaces();
        test_captures_stderr_and_nonzero_exit();
        test_missing_executable_returns_127();
        test_executable_can_be_resolved_from_path();
        test_supplies_a_pinned_descriptor_as_child_stdin();
        test_launch_does_not_allocate_in_a_multithreaded_child();
        test_cancellation_terminates_term_ignoring_descendant();
        test_cancellation_reaps_child_that_closed_its_pipes_and_ignores_term();
        test_cancellation_kills_group_after_leader_and_pipes_exit();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
