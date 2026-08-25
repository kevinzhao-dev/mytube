#include "process_runner.h"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

extern char** environ;

namespace vt {
namespace {

std::atomic<std::int64_t> process_cancellation_grace_ms{1000};

struct Pipe {
    int read_fd = -1;
    int write_fd = -1;
};

Pipe make_pipe() {
    int fds[2];
    if (pipe(fds) != 0) {
        throw std::runtime_error("pipe failed: " + std::string(std::strerror(errno)));
    }
    return Pipe{fds[0], fds[1]};
}

void close_if_open(int& fd) {
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

void set_nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        throw std::runtime_error("fcntl get failed: " + std::string(std::strerror(errno)));
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        throw std::runtime_error("fcntl set failed: " + std::string(std::strerror(errno)));
    }
}

std::vector<char*> build_argv(const CommandSpec& command) {
    std::vector<char*> argv;
    argv.reserve(command.args.size() + 2);
    argv.push_back(const_cast<char*>(command.executable.c_str()));
    for (const std::string& arg : command.args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    return argv;
}

void read_available(int fd, std::string& output, bool& open) {
    char buffer[4096];
    while (true) {
        const ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count > 0) {
            output.append(buffer, static_cast<std::size_t>(count));
            continue;
        }
        if (count == 0) {
            open = false;
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        throw std::runtime_error("read failed: " + std::string(std::strerror(errno)));
    }
}

int exit_code_from_status(int status) {
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return status;
}

bool reap_child_nonblocking(pid_t child, int& exit_code) {
    int status = 0;
    while (true) {
        const pid_t result = waitpid(child, &status, WNOHANG);
        if (result == 0) {
            return false;
        }
        if (result == child) {
            exit_code = exit_code_from_status(status);
            return true;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        throw std::runtime_error("waitpid failed: " + std::string(std::strerror(errno)));
    }
}

bool process_group_exists(pid_t group_leader) {
    if (kill(-group_leader, 0) == 0) {
        return true;
    }
    return errno == EPERM;
}

}  // namespace

void set_process_cancellation_grace(std::chrono::milliseconds grace) {
    if (grace.count() < 0) {
        throw std::invalid_argument("process cancellation grace must not be negative");
    }
    process_cancellation_grace_ms.store(grace.count());
}

ProcessResult run_process(const CommandSpec& command,
                          const CancellationCheck& cancellation_requested) {
    Pipe stdout_pipe = make_pipe();
    Pipe stderr_pipe = make_pipe();
    std::vector<char*> argv = build_argv(command);

    posix_spawn_file_actions_t file_actions;
    int spawn_error = posix_spawn_file_actions_init(&file_actions);
    const bool file_actions_initialized = spawn_error == 0;
    if (spawn_error == 0) {
        spawn_error = posix_spawn_file_actions_adddup2(
            &file_actions, stdout_pipe.write_fd, STDOUT_FILENO);
    }
    if (spawn_error == 0) {
        spawn_error = posix_spawn_file_actions_adddup2(
            &file_actions, stderr_pipe.write_fd, STDERR_FILENO);
    }
    if (spawn_error == 0 && command.stdin_fd >= 0) {
        spawn_error = posix_spawn_file_actions_adddup2(
            &file_actions, command.stdin_fd, STDIN_FILENO);
    }
    for (int fd : {stdout_pipe.read_fd,
                   stdout_pipe.write_fd,
                   stderr_pipe.read_fd,
                   stderr_pipe.write_fd}) {
        if (spawn_error == 0) {
            spawn_error = posix_spawn_file_actions_addclose(&file_actions, fd);
        }
    }

    posix_spawnattr_t attributes;
    bool attributes_initialized = false;
    if (spawn_error == 0) {
        spawn_error = posix_spawnattr_init(&attributes);
        attributes_initialized = spawn_error == 0;
    }
    if (spawn_error == 0) {
        spawn_error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    }
    if (spawn_error == 0) {
        spawn_error = posix_spawnattr_setpgroup(&attributes, 0);
    }

    pid_t child = -1;
    if (spawn_error == 0) {
        spawn_error = posix_spawnp(
            &child,
            command.executable.c_str(),
            &file_actions,
            &attributes,
            argv.data(),
            environ);
    }
    if (attributes_initialized) {
        posix_spawnattr_destroy(&attributes);
    }
    if (file_actions_initialized) {
        posix_spawn_file_actions_destroy(&file_actions);
    }
    if (spawn_error != 0) {
        close_if_open(stdout_pipe.read_fd);
        close_if_open(stdout_pipe.write_fd);
        close_if_open(stderr_pipe.read_fd);
        close_if_open(stderr_pipe.write_fd);
        return ProcessResult{
            127,
            "",
            "exec failed: " + std::string(std::strerror(spawn_error)) + "\n",
        };
    }

    close_if_open(stdout_pipe.write_fd);
    close_if_open(stderr_pipe.write_fd);
    set_nonblocking(stdout_pipe.read_fd);
    set_nonblocking(stderr_pipe.read_fd);

    ProcessResult result;
    bool stdout_open = true;
    bool stderr_open = true;
    bool cancellation_observed = false;
    bool sent_sigkill = false;
    bool child_reaped = false;
    const std::chrono::milliseconds cancellation_grace(
        process_cancellation_grace_ms.load());
    std::chrono::steady_clock::time_point cancellation_started;

    while (true) {
        if (cancellation_requested && cancellation_requested()) {
            if (!cancellation_observed) {
                cancellation_observed = true;
                cancellation_started = std::chrono::steady_clock::now();
                (void)kill(-child, SIGTERM);
            } else if (!sent_sigkill &&
                       std::chrono::steady_clock::now() - cancellation_started >=
                           cancellation_grace) {
                sent_sigkill = true;
                (void)kill(-child, SIGKILL);
            }
        }

        if (!child_reaped) {
            child_reaped = reap_child_nonblocking(child, result.exit_code);
        }
        const bool group_still_needs_kill =
            cancellation_observed && !sent_sigkill && process_group_exists(child);
        if (child_reaped && !stdout_open && !stderr_open &&
            !group_still_needs_kill) {
            break;
        }

        pollfd fds[2];
        nfds_t count = 0;
        if (stdout_open) {
            fds[count++] = pollfd{stdout_pipe.read_fd, POLLIN | POLLHUP, 0};
        }
        if (stderr_open) {
            fds[count++] = pollfd{stderr_pipe.read_fd, POLLIN | POLLHUP, 0};
        }

        const int timeout_ms = cancellation_requested || count == 0 ? 25 : -1;
        const int poll_result = poll(fds, count, timeout_ms);
        if (poll_result < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error("poll failed: " + std::string(std::strerror(errno)));
        }

        std::size_t index = 0;
        if (stdout_open) {
            if ((fds[index].revents & (POLLIN | POLLHUP)) != 0) {
                read_available(stdout_pipe.read_fd, result.stdout_text, stdout_open);
            }
            ++index;
        }
        if (stderr_open) {
            if ((fds[index].revents & (POLLIN | POLLHUP)) != 0) {
                read_available(stderr_pipe.read_fd, result.stderr_text, stderr_open);
            }
        }
    }

    close_if_open(stdout_pipe.read_fd);
    close_if_open(stderr_pipe.read_fd);
    if (cancellation_observed ||
        (cancellation_requested && cancellation_requested())) {
        throw std::runtime_error("process cancelled");
    }
    return result;
}

}  // namespace vt
