#include "process_runner.h"

#include <sqlite3.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

void expect(bool condition, const std::string& message);

fs::path source_dir() {
    return fs::path(VIDEO_TRANSLATOR_SOURCE_DIR);
}

fs::path make_case_dir() {
    fs::path dir = fs::temp_directory_path() / "video_translator_run_script_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& path, const std::string& body) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string hex_bytes(const std::string& value) {
    const char digits[] = "0123456789abcdef";
    std::string out;
    for (const unsigned char byte : value) {
        out.push_back(digits[(byte >> 4) & 0x0f]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

bool sqlite_json_valid(const std::string& body) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(":memory:", &db) == SQLITE_OK,
           "SQLite JSON parser should open");
    sqlite3_stmt* statement = nullptr;
    expect(sqlite3_prepare_v2(db, "SELECT json_valid(?);", -1, &statement, nullptr) ==
               SQLITE_OK,
           "SQLite JSON validation should prepare");
    sqlite3_bind_text(
        statement, 1, body.data(), static_cast<int>(body.size()), SQLITE_TRANSIENT);
    const bool valid =
        sqlite3_step(statement) == SQLITE_ROW && sqlite3_column_int(statement, 0) == 1;
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return valid;
}

std::string sqlite_json_text(const std::string& body, const std::string& path) {
    sqlite3* db = nullptr;
    expect(sqlite3_open(":memory:", &db) == SQLITE_OK,
           "SQLite JSON extractor should open");
    sqlite3_stmt* statement = nullptr;
    expect(sqlite3_prepare_v2(db, "SELECT json_extract(?, ?);", -1, &statement, nullptr) ==
               SQLITE_OK,
           "SQLite JSON extraction should prepare");
    sqlite3_bind_text(
        statement, 1, body.data(), static_cast<int>(body.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(statement, 2, path.c_str(), -1, SQLITE_TRANSIENT);
    expect(sqlite3_step(statement) == SQLITE_ROW,
           "SQLite JSON extraction should return one row");
    const char* value = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
    const int size = sqlite3_column_bytes(statement, 0);
    const std::string extracted = value == nullptr ? "" : std::string(value, size);
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return extracted;
}

void expect_valid_json_lines(const std::string& body, const std::string& context) {
    std::size_t start = 0;
    std::size_t count = 0;
    while (start < body.size()) {
        const std::size_t end = body.find('\n', start);
        const std::string line = body.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty()) {
            expect(sqlite_json_valid(line), context + " should contain only valid JSON lines");
            ++count;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    expect(count > 0, context + " should contain at least one JSON event");
}

void write_executable(const fs::path& path,
                      const std::string& body = "#!/bin/sh\nexit 0\n") {
    write_file(path, body);
    fs::permissions(path, fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write);
}

void write_healthy_llamacpp_curl(const fs::path& path,
                                 const std::string& model = "qwen3.8-27b-local") {
    write_executable(
        path,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"object\":\"list\",\"data\":[{\"id\":\"" +
            model +
            "\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 0\n");
}

void expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

vt::ProcessResult run_script(std::initializer_list<std::string> args) {
    fs::path script = source_dir() / "scripts" / "run.sh";
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args.push_back(script.string());
    for (const std::string& arg : args) {
        command.args.push_back(arg);
    }
    return vt::run_process(command);
}

vt::ProcessResult run_script_vector(const std::vector<std::string>& args) {
    fs::path script = source_dir() / "scripts" / "run.sh";
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args.push_back(script.string());
    command.args.insert(command.args.end(), args.begin(), args.end());
    return vt::run_process(command);
}

vt::ProcessResult run_video_translator(const std::vector<std::string>& args) {
    vt::CommandSpec command;
    command.executable = VIDEO_TRANSLATOR_BINARY;
    command.args = args;
    return vt::run_process(command);
}

std::string filesystem_identity(const fs::path& path, bool device) {
    struct stat info {};
    expect(::stat(path.c_str(), &info) == 0,
           "endpoint broker fixture should stat " + path.string());
    return std::to_string(static_cast<std::uintmax_t>(
        device ? info.st_dev : info.st_ino));
}

vt::ProcessResult run_script_vector_with_environment_and_deadline(
    const std::vector<std::string>& args,
    const std::vector<std::string>& environment,
    std::chrono::milliseconds timeout) {
    fs::path script = source_dir() / "scripts" / "run.sh";
    vt::CommandSpec command;
    command.executable = "/usr/bin/env";
    command.args = environment;
    command.args.push_back("/bin/bash");
    command.args.push_back(script.string());
    command.args.insert(command.args.end(), args.begin(), args.end());
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    try {
        return vt::run_process(command, [&]() {
            return std::chrono::steady_clock::now() >= deadline;
        });
    } catch (const std::exception& error) {
        throw std::runtime_error(
            "runner exceeded its test deadline: " + std::string(error.what()));
    }
}

vt::ProcessResult run_command_with_deadline(const vt::CommandSpec& command,
                                            std::chrono::milliseconds timeout,
                                            const std::string& label) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    try {
        return vt::run_process(command, [&]() {
            return std::chrono::steady_clock::now() >= deadline;
        });
    } catch (const std::exception& error) {
        throw std::runtime_error(
            label + " exceeded its test deadline: " + error.what());
    }
}

class StalledHttpServer {
  public:
    StalledHttpServer() {
        listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            throw std::runtime_error("could not create stalled HTTP test socket");
        }
        int reuse = 1;
        (void)setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listen_fd_, 8) != 0) {
            close(listen_fd_);
            throw std::runtime_error("could not bind stalled HTTP test socket");
        }
        socklen_t address_size = sizeof(address);
        if (getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&address), &address_size) != 0) {
            close(listen_fd_);
            throw std::runtime_error("could not inspect stalled HTTP test socket");
        }
        port_ = ntohs(address.sin_port);
        thread_ = std::thread([this]() { accept_connections(); });
    }

    ~StalledHttpServer() {
        stopping_.store(true);
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (const int client : clients_) {
            shutdown(client, SHUT_RDWR);
            close(client);
        }
    }

    unsigned short port() const { return port_; }

  private:
    void accept_connections() {
        while (!stopping_.load()) {
            const int client = accept(listen_fd_, nullptr, nullptr);
            if (client < 0) {
                if (stopping_.load()) {
                    return;
                }
                continue;
            }
            std::lock_guard<std::mutex> lock(clients_mutex_);
            clients_.push_back(client);
        }
    }

    int listen_fd_ = -1;
    unsigned short port_ = 0;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
    std::mutex clients_mutex_;
    std::vector<int> clients_;
};

bool process_exists(int pid) {
    return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

bool process_group_exists(int process_group) {
    return process_group > 1 &&
           (kill(-process_group, 0) == 0 || errno == EPERM);
}

bool wait_for_process_exit(int pid, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (!process_exists(pid)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return !process_exists(pid);
}

std::size_t count_occurrences(const std::string& body, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t offset = 0;
         (offset = body.find(needle, offset)) != std::string::npos;
         offset += needle.size()) {
        ++count;
    }
    return count;
}

std::string shell_quote(const std::string& value) {
    std::string quoted = "'";
    for (const char c : value) {
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted += c;
        }
    }
    quoted += "'";
    return quoted;
}

struct FakeRuntime {
    fs::path video_translator;
    fs::path ffmpeg;
    fs::path curl;
    fs::path whisper_cli;
    fs::path whisper_model;
    fs::path llama_server;
    fs::path llama_model;
    fs::path workspace;
};

FakeRuntime make_fake_runtime(const fs::path& dir) {
    FakeRuntime runtime;
    runtime.video_translator = dir / "video-translator";
    runtime.ffmpeg = dir / "ffmpeg";
    runtime.curl = dir / "curl";
    runtime.whisper_cli = dir / "whisper-cli";
    runtime.whisper_model = dir / "ggml-large-v3-turbo.bin";
    runtime.llama_server = dir / "llama-server";
    runtime.llama_model = dir / "qwen3.8.gguf";
    runtime.workspace = dir / "workspace";

    write_executable(runtime.video_translator);
    write_executable(runtime.ffmpeg);
    write_executable(runtime.curl);
    write_executable(runtime.whisper_cli);
    write_executable(runtime.llama_server);
    write_file(runtime.whisper_model, "fake whisper model");
    write_file(runtime.llama_model, "fake llama model");
    return runtime;
}

std::vector<std::string> runtime_args(const FakeRuntime& runtime) {
    return {
        "--workspace-root", runtime.workspace.string(),
        "--video-translator-bin", runtime.video_translator.string(),
        "--ffmpeg", runtime.ffmpeg.string(),
        "--curl", runtime.curl.string(),
        "--whisper-cli", runtime.whisper_cli.string(),
        "--whisper-model", runtime.whisper_model.string(),
        "--llama-server", runtime.llama_server.string(),
        "--llama-model", runtime.llama_model.string(),
        "--translator-model", "qwen3.8-27b-local",
        "--port", "19090",
    };
}

std::vector<std::string> mode_runtime_args(const std::string& mode,
                                           const FakeRuntime& runtime) {
    std::vector<std::string> args{mode};
    const std::vector<std::string> configured = runtime_args(runtime);
    args.insert(args.end(), configured.begin(), configured.end());
    args.push_back("--plain");
    return args;
}

void test_preflight_reports_missing_runtime_as_one_json_document() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    fs::remove(runtime.whisper_model);

    std::vector<std::string> args = mode_runtime_args("preflight", runtime);
    args.push_back("--json");
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 2, "missing whisper model should fail preflight");
    expect(result.stdout_text.find("\"name\":\"whisper_model\"") !=
               std::string::npos,
           "preflight should identify the missing model");
    expect(result.stdout_text.find("\"ok\":false") != std::string::npos,
           "preflight should report failure as JSON");
    expect(count_occurrences(result.stdout_text, "{\"ok\":") == 1,
           "JSON preflight should write exactly one document to stdout");
    expect(result.stdout_text.find("not found:") == std::string::npos,
           "JSON preflight should keep diagnostic prose off stdout");
}

void test_preflight_accepts_complete_runtime_and_installed_sibling_binary() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path installed_dir = dir / "installed";
    const fs::path runner_dir = installed_dir / "translator";
    const fs::path installed_script = runner_dir / "run.sh";
    fs::create_directories(runner_dir);
    fs::copy_file(source_dir() / "scripts" / "run.sh", installed_script);
    fs::copy_file(source_dir() / "scripts" / "lib-terminal-ui.sh",
                  runner_dir / "lib-terminal-ui.sh");
    fs::copy_file(source_dir() / "scripts" / "lib-endpoint-broker.sh",
                  runner_dir / "lib-endpoint-broker.sh");
    fs::permissions(installed_script,
                    fs::perms::owner_exec | fs::perms::owner_read |
                        fs::perms::owner_write);
    fs::copy_file(runtime.video_translator, installed_dir / "video-translator");
    fs::permissions(installed_dir / "video-translator",
                    fs::perms::owner_exec | fs::perms::owner_read |
                        fs::perms::owner_write);

    std::vector<std::string> args{
        "preflight", "--json", "--plain",
        "--ffmpeg", runtime.ffmpeg.string(),
        "--curl", runtime.curl.string(),
        "--whisper-cli", runtime.whisper_cli.string(),
        "--whisper-model", runtime.whisper_model.string(),
        "--llama-server", runtime.llama_server.string(),
        "--llama-model", runtime.llama_model.string(),
    };
    vt::CommandSpec command;
    command.executable = "/usr/bin/env";
    command.args = {"-u", "VIDEO_TRANSLATOR_BIN", "/bin/bash",
                    installed_script.string()};
    command.args.insert(command.args.end(), args.begin(), args.end());
    const vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0,
           "complete installed runtime should pass preflight: " + result.stderr_text);
    expect(result.stdout_text == "{\"ok\":true,\"errors\":[]}\n",
           "successful JSON preflight should be stable and contain no prose");
}

void test_preflight_json_escapes_every_shell_representable_c0_byte() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    std::string controls;
    for (int value = 1; value <= 0x1f; ++value) {
        controls.push_back(static_cast<char>(value));
    }
    runtime.whisper_model = dir / (std::string(u8"missing-臺灣-日本語-") + controls);

    std::vector<std::string> args = mode_runtime_args("preflight", runtime);
    args.push_back("--json");
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 2,
           "the deliberately missing control-byte path should fail preflight");
    expect(sqlite_json_valid(result.stdout_text),
           "preflight output should remain valid parsed JSON for every C0 byte");
    const std::string parsed_path =
        sqlite_json_text(result.stdout_text, "$.errors[0].path");
    expect(parsed_path == runtime.whisper_model.string(),
           "parsed preflight JSON should round-trip UTF-8 and every shell-representable "
           "C0 byte; expected=" + hex_bytes(runtime.whisper_model.string()) +
           " actual=" + hex_bytes(parsed_path));
    expect(count_occurrences(result.stdout_text, "{\"ok\":") == 1,
           "control-byte preflight should still emit exactly one JSON document");

    const char* short_escapes[] = {"\\b", "\\t", "\\n", "\\f", "\\r"};
    for (const char* escaped : short_escapes) {
        expect(result.stdout_text.find(escaped) != std::string::npos,
               "preflight JSON should use a valid short control escape");
    }
    for (int value = 1; value <= 0x1f; ++value) {
        if (value == 0x08 || value == 0x09 || value == 0x0a ||
            value == 0x0c || value == 0x0d) {
            continue;
        }
        const char hex[] = "0123456789abcdef";
        std::string escaped = "\\u00";
        escaped.push_back(hex[(value >> 4) & 0x0f]);
        escaped.push_back(hex[value & 0x0f]);
        expect(result.stdout_text.find(escaped) != std::string::npos,
               "preflight JSON should use a Unicode escape for every remaining C0 byte");
    }
}

void test_queue_drain_starts_one_server_and_one_whole_stage_worker() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path healthy_marker = dir / "llama-healthy";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'llama-server|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap \"printf 'llama-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  printf 'job|1\\njob|2\\njob|3\\n' >> '" + tool_log.string() + "'\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-three-jobs");
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0, "queue drain should succeed: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    expect(count_occurrences(log, "llama-server|") == 1,
           "three whole jobs should reuse one llama server");
    expect(count_occurrences(log, "video-translator|queue-worker") == 1,
           "queue drain should own exactly one worker process");
    expect(count_occurrences(log, "job|") == 3,
           "the single draining worker fixture should process all three jobs");
    expect(log.find("--drain --stages whole") != std::string::npos,
           "queue drain worker should finish whole jobs sequentially");
    expect(log.find("video-translator|queue-release-worker") != std::string::npos,
           "queue drain exit should release the worker's leases");
    expect(log.find("llama-stopped") != std::string::npos,
           "queue drain should stop the llama server it started");
}

void test_queue_drain_broker_reuses_a_later_compatible_endpoint() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *':18080/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18080/v1/models'*) printf '<html>Open WebUI</html>\\n'; exit 0 ;;\n"
        "  *':18081/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18081/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'unexpected-llama-start|%s\\n' \"$*\" >> '" +
            tool_log.string() + "'\n"
        "exit 19\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    expect(port != args.end() && std::next(port) != args.end(),
           "runtime args should contain a preferred broker port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", "web-broker-reuse", "--json-events"});

    const vt::ProcessResult result = run_script_vector(args);
    expect(result.exit_code == 0,
           "broker should reuse the compatible later endpoint: " + result.stderr_text);
    expect_valid_json_lines(result.stdout_text, "broker stdout");
    expect(result.stdout_text.find(
               "{\"type\":\"candidate-rejected\",\"port\":18080,"
               "\"category\":\"incompatible_http\"}") != std::string::npos,
           "broker should report the incompatible 18080 without its response body");
    expect(result.stdout_text.find(
               "{\"type\":\"endpoint\",\"action\":\"reused\","
               "\"model\":\"qwen3.8-27b-local\","
               "\"baseUrl\":\"http://127.0.0.1:18081/v1\"}") !=
               std::string::npos,
           "broker should report the compatible reused endpoint");
    expect(result.stdout_text.find("Open WebUI") == std::string::npos,
           "broker events must never expose an incompatible response body");

    const std::string log = read_file(tool_log);
    expect(log.find("unexpected-llama-start|") == std::string::npos,
           "broker must not start a duplicate server when a compatible endpoint exists");
    expect(log.find("--managed-translator-base-url http://127.0.0.1:18081/v1") !=
               std::string::npos,
           "queue worker must receive the exact broker-selected endpoint");
    expect(log.find("--managed-translator-model qwen3.8-27b-local") != std::string::npos,
           "queue worker must receive the broker-selected model contract");
}

vt::ProcessResult run_queue_drain_with_routes(const FakeRuntime& runtime,
                                              const std::string& routes,
                                              const std::string& worker_id) {
    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", worker_id, "--json-events"});
    return run_script_vector_with_environment_and_deadline(
        args, {"TRANSLATOR_ENDPOINTS=" + routes}, std::chrono::seconds(30));
}

void test_queue_drain_prefers_an_available_remote_route() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "printf 'curl|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "case \"$*\" in\n"
        "  *'spark.test:30000/v1/models'*) "
            "printf '{\"data\":[{\"id\": \"qwen38\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'unexpected-llama-start|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 19\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    const vt::ProcessResult result = run_queue_drain_with_routes(
        runtime, "spark|http://spark.test:30000/v1/|qwen38,local", "web-route-remote");

    expect(result.exit_code == 0,
           "queue drain should use the remote route: " + result.stderr_text);
    expect_valid_json_lines(result.stdout_text, "remote route stdout");
    expect(result.stdout_text.find(
               "{\"type\":\"endpoint\",\"action\":\"remote\",\"model\":\"qwen38\","
               "\"baseUrl\":\"http://spark.test:30000/v1\"}") != std::string::npos,
           "queue drain should report the selected remote route");
    const std::string log = read_file(tool_log);
    expect(log.find(":18080/") == std::string::npos,
           "a reachable higher-priority route must not probe the local broker");
    expect(log.find("unexpected-llama-start|") == std::string::npos,
           "a reachable remote route must not start llama.cpp");
    expect(log.find("--managed-translator-base-url http://spark.test:30000/v1 "
                    "--managed-translator-model qwen38") != std::string::npos,
           "queue worker must receive the remote route endpoint and model");
}

void test_queue_drain_falls_back_to_local_when_remote_is_unreachable() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *':18080/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18080/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "  *'gpu.test:8000/v1/models'*) printf '{\"data\":[{\"id\":\"other\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    const vt::ProcessResult result = run_queue_drain_with_routes(
        runtime,
        "spark|http://spark.test:30000/v1|qwen38,gpu|https://gpu.test:8000/v1,local",
        "web-route-fallback");

    expect(result.exit_code == 0,
           "queue drain should fall back to local: " + result.stderr_text);
    expect_valid_json_lines(result.stdout_text, "fallback route stdout");
    expect(result.stdout_text.find(
               "{\"type\":\"route-rejected\",\"route\":\"spark\","
               "\"category\":\"transport_unavailable\"}") != std::string::npos,
           "queue drain should report the unreachable remote route");
    expect(result.stdout_text.find(
               "{\"type\":\"route-rejected\",\"route\":\"gpu\","
               "\"category\":\"incompatible_http\"}") != std::string::npos,
           "queue drain should reject a remote route that lacks the model");
    expect(result.stdout_text.find(
               "{\"type\":\"endpoint\",\"action\":\"reused\","
               "\"model\":\"qwen3.8-27b-local\","
               "\"baseUrl\":\"http://127.0.0.1:18080/v1\"}") != std::string::npos,
           "queue drain should reuse the local endpoint after remote routes fail");
    expect(read_file(tool_log).find(
               "--managed-translator-base-url http://127.0.0.1:18080/v1 "
               "--managed-translator-model qwen3.8-27b-local") != std::string::npos,
           "queue worker must receive the local route endpoint and model");
}

void test_queue_drain_reports_exhausted_routes() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_executable(runtime.curl, "#!/bin/sh\nexit 7\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    const vt::ProcessResult result = run_queue_drain_with_routes(
        runtime, "spark|http://spark.test:30000/v1|qwen38", "web-route-exhausted");

    expect(result.exit_code != 0, "queue drain should fail when every route is unavailable");
    expect_valid_json_lines(result.stdout_text, "exhausted route stdout");
    expect(result.stdout_text.find(
               "{\"type\":\"error\",\"category\":\"endpoint_routes_exhausted\","
               "\"message\":\"No translator endpoint route is available (tried: spark)\"}") !=
               std::string::npos,
           "queue drain should report the exhausted route list");
    expect(!fs::exists(tool_log) ||
               read_file(tool_log).find("video-translator|queue-worker") == std::string::npos,
           "queue drain must not start a worker without an endpoint");
}

void test_queue_drain_never_starts_an_incomplete_local_fallback() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    fs::remove(runtime.llama_model);
    write_executable(runtime.curl, "#!/bin/sh\nexit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'unexpected-llama-start|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 19\n");

    const vt::ProcessResult result = run_queue_drain_with_routes(
        runtime, "spark|http://spark.test:30000/v1|qwen38,local", "web-route-incomplete");

    expect(result.exit_code != 0,
           "queue drain should fail when spark is down and local cannot start");
    expect(result.stdout_text.find("\"category\":\"endpoint_routes_exhausted\"") !=
               std::string::npos,
           "queue drain should report exhausted routes: " + result.stdout_text);
    expect(!fs::exists(tool_log),
           "queue drain must not start llama.cpp without its configured model");
}

void test_preflight_skips_local_runtime_for_remote_only_routes() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    fs::remove(runtime.llama_model);
    fs::remove(runtime.llama_server);

    std::vector<std::string> preflight_args = mode_runtime_args("preflight", runtime);
    preflight_args.push_back("--json");

    const vt::ProcessResult remote_only = run_script_vector_with_environment_and_deadline(
        preflight_args, {"TRANSLATOR_ENDPOINTS=spark|http://spark.test:30000/v1|qwen38"},
        std::chrono::seconds(10));
    expect(remote_only.exit_code == 0,
           "remote-only routes should not require llama.cpp: " + remote_only.stdout_text);

    const vt::ProcessResult local_fallback = run_script_vector_with_environment_and_deadline(
        preflight_args, {"TRANSLATOR_ENDPOINTS=spark|http://spark.test:30000/v1,local"},
        std::chrono::seconds(10));
    expect(local_fallback.exit_code == 0,
           "an incomplete local fallback route should not block preflight: " +
               local_fallback.stdout_text);

    const vt::ProcessResult local_only = run_script_vector_with_environment_and_deadline(
        preflight_args, {"TRANSLATOR_ENDPOINTS=local"}, std::chrono::seconds(10));
    expect(local_only.exit_code == 2 &&
               local_only.stdout_text.find("\"name\":\"llama_model\"") != std::string::npos,
           "a sole local route should still require the llama.cpp model");

    const vt::ProcessResult invalid = run_script_vector_with_environment_and_deadline(
        preflight_args, {"TRANSLATOR_ENDPOINTS=spark|ftp://spark.test/v1"},
        std::chrono::seconds(10));
    expect(invalid.exit_code == 2 &&
               invalid.stdout_text.find("\"name\":\"translator_endpoints\"") !=
                   std::string::npos,
           "an invalid route should fail preflight: " + invalid.stdout_text);
}

void test_queue_drain_broker_starts_the_first_available_later_endpoint() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path healthy_18081 = dir / "healthy-18081";
    const fs::path stopped_18081 = dir / "stopped-18081";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *':18080/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18080/v1/models'*) printf '<html>Open WebUI</html>\\n'; exit 0 ;;\n"
        "  *':18081/health'*) [ -f '" + healthy_18081.string() + "' ] || exit 7; "
            "printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18081/v1/models'*) [ -f '" + healthy_18081.string() + "' ] || exit 7; "
            "printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "port=''\n"
        "while [ $# -gt 0 ]; do\n"
        "  if [ \"$1\" = --port ]; then shift; port=\"$1\"; fi\n"
        "  shift\n"
        "done\n"
        "printf 'llama-start|%s\\n' \"${port}\" >> '" + tool_log.string() + "'\n"
        "[ \"${port}\" = 18081 ] || exit 91\n"
        ": > '" + healthy_18081.string() + "'\n"
        "trap \"touch '" + stopped_18081.string() + "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", "web-broker-start", "--json-events"});
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0,
           "broker should start a later available endpoint: " + result.stderr_text);
    expect_valid_json_lines(result.stdout_text, "owned broker stdout");
    expect(result.stdout_text.find(
               "\"action\":\"started\",\"model\":\"qwen3.8-27b-local\","
               "\"baseUrl\":\"http://127.0.0.1:18081/v1\"") != std::string::npos,
           "broker should report the owned endpoint it started");
    const std::string log = read_file(tool_log);
    expect(log.find("llama-start|18081") != std::string::npos,
           "broker should start the first transport-unavailable later candidate");
    expect(log.find("--managed-translator-base-url http://127.0.0.1:18081/v1") !=
               std::string::npos,
           "owned broker endpoint should be passed to the queue worker");
    expect(fs::exists(stopped_18081),
           "queue drain cleanup should stop the server it started");
}

void test_queue_drain_broker_recovers_from_a_bind_race() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path healthy_18082 = dir / "healthy-18082";
    const fs::path stopped_18082 = dir / "stopped-18082";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *':18080/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18080/v1/models'*) printf '{}\\n'; exit 0 ;;\n"
        "  *':18082/health'*) [ -f '" + healthy_18082.string() + "' ] || exit 7; "
            "printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18082/v1/models'*) [ -f '" + healthy_18082.string() + "' ] || exit 7; "
            "printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "port=''\n"
        "while [ $# -gt 0 ]; do\n"
        "  if [ \"$1\" = --port ]; then shift; port=\"$1\"; fi\n"
        "  shift\n"
        "done\n"
        "printf 'llama-start|%s\\n' \"${port}\" >> '" + tool_log.string() + "'\n"
        "if [ \"${port}\" = 18081 ]; then exit 98; fi\n"
        "[ \"${port}\" = 18082 ] || exit 91\n"
        ": > '" + healthy_18082.string() + "'\n"
        "trap \"touch '" + stopped_18082.string() + "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(runtime.video_translator, "#!/bin/sh\nexit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", "web-broker-race", "--json-events"});
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0,
           "broker should recover from a bind-race child exit: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    expect(log.find("llama-start|18081") != std::string::npos &&
               log.find("llama-start|18082") != std::string::npos,
           "broker should reap the failed candidate and start the next one");
    expect(result.stdout_text.find(
               "\"category\":\"startup_failed\"") != std::string::npos,
           "broker should report the failed startup candidate");
    expect(result.stdout_text.find(
               "\"baseUrl\":\"http://127.0.0.1:18082/v1\"") != std::string::npos,
           "broker should report the endpoint selected after the race");
    expect(fs::exists(stopped_18082),
           "the post-race owned endpoint should still be stopped after drain");
}

void test_queue_drain_broker_fails_before_worker_when_range_is_exhausted() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"wrong-model\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'unexpected-start\\n' >> '" + tool_log.string() + "'\n"
        "exit 0\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'unexpected-worker|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", "web-broker-exhausted", "--json-events"});
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code != 0,
           "broker should fail when every managed candidate is incompatible");
    expect_valid_json_lines(result.stdout_text, "exhausted broker stdout");
    expect(count_occurrences(result.stdout_text, "\"type\":\"candidate-rejected\"") ==
               10,
           "broker should inspect each managed port exactly once");
    expect(result.stdout_text.find(
               "\"type\":\"error\",\"category\":\"endpoint_range_exhausted\"") !=
               std::string::npos,
           "broker should emit an actionable terminal range error");
    expect(!fs::exists(tool_log),
           "range exhaustion should happen before any queue or server mutation");
}

void test_real_queue_drain_uses_the_broker_selected_endpoint_for_a_strict_job() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    runtime.video_translator = VIDEO_TRANSLATOR_BINARY;
    const fs::path library_root = dir / "library";
    const fs::path input = library_root / "strict-managed.mp4";
    const fs::path curl_log = dir / "curl.log";
    const fs::path stale_endpoint_used = dir / "stale-endpoint-used";
    const fs::path llama_started = dir / "llama-started";
    fs::create_directories(library_root);
    write_file(input, "fake mp4 bytes");
    write_executable(
        runtime.ffmpeg,
        "#!/bin/sh\n"
        "last=''\n"
        "for arg in \"$@\"; do last=\"$arg\"; done\n"
        "printf 'wav bytes' > \"$last\"\n");
    write_executable(
        runtime.whisper_cli,
        "#!/bin/sh\n"
        "prefix=''\n"
        "while [ $# -gt 0 ]; do\n"
        "  if [ \"$1\" = -of ]; then shift; prefix=\"$1\"; fi\n"
        "  shift\n"
        "done\n"
        "printf '%s\\n' '{\"transcription\":[{\"offsets\":{\"from\":1000,"
            "\"to\":2500},\"text\":\"こんにちは\"}]}' > \"${prefix}.json\"\n");
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> '" + curl_log.string() + "'\n"
        "case \"$*\" in\n"
        "  *':18080/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18080/v1/models'*) printf '<html>Open WebUI</html>\\n'; exit 0 ;;\n"
        "  *':18080/v1/chat/completions'*) : > '" + stale_endpoint_used.string() +
            "'; exit 22 ;;\n"
        "  *':18081/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *':18081/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "  *':18081/v1/chat/completions'*) "
            "printf '{\"choices\":[{\"message\":{\"content\":\"你好\"}}]}'; exit 0 ;;\n"
        "esac\n"
        "exit 7\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        ": > '" + llama_started.string() + "'\n"
        "exit 90\n");

    const fs::path canonical_root = fs::canonical(library_root);
    const fs::path canonical_input = fs::canonical(input);
    std::vector<std::string> submit_args = runtime_args(runtime);
    submit_args.insert(submit_args.end(), {
        "--queue-submit", "--queue-mode", "whole",
        "--translator-endpoint-policy", "managed", "--containment-policy",
        "canonical-v1", "--logical-input-path", input.string(),
        "--permitted-library-root", canonical_root.string(),
        "--permitted-library-root-device", filesystem_identity(canonical_root, true),
        "--permitted-library-root-inode", filesystem_identity(canonical_root, false),
        "--input-device", filesystem_identity(canonical_input, true),
        "--input-inode", filesystem_identity(canonical_input, false),
        canonical_input.string(),
    });
    const vt::ProcessResult submit = run_script_vector(submit_args);
    expect(submit.exit_code == 0,
           "real strict managed job should submit: " + submit.stderr_text);

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    const auto port = std::find(args.begin(), args.end(), "--port");
    *std::next(port) = "18080";
    args.insert(args.end(), {"--worker-id", "web-real-broker", "--json-events"});
    const vt::ProcessResult drain = run_script_vector(args);

    expect(drain.exit_code == 0,
           "real queue drain should use the broker endpoint: " + drain.stderr_text);
    expect(drain.stdout_text.find(
               "\"action\":\"reused\",\"model\":\"qwen3.8-27b-local\","
               "\"baseUrl\":\"http://127.0.0.1:18081/v1\"") != std::string::npos,
           "real queue drain should report the reused 18081 endpoint");
    expect(fs::is_regular_file(library_root / "strict-managed.srt"),
           "real managed worker should publish the adjacent subtitle");
    expect(!fs::exists(stale_endpoint_used),
           "real managed worker must not call the stale saved 18080 endpoint");
    expect(!fs::exists(llama_started),
           "real drain must not start another server when 18081 is compatible");
    const std::string curl_calls = read_file(curl_log);
    expect(curl_calls.find(":18081/v1/chat/completions") != std::string::npos,
           "real translation request should use the broker-selected 18081 endpoint");

    const vt::ProcessResult status = run_video_translator({
        "queue-status", "--json", "--workspace-root", runtime.workspace.string(),
    });
    expect(status.exit_code == 0 &&
               status.stdout_text.find("\"status\":\"succeeded\"") !=
                   std::string::npos,
           "real brokered queue job should finish succeeded");
}

void test_queue_drain_reaps_cancelled_watchdog_groups_before_returning() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path sleep_pid_file = dir / "sleep.pids";
    const fs::path fake_sleep = dir / "sleep";
    write_executable(
        fake_sleep,
        "#!/bin/bash\n"
        "set -m\n"
        "/bin/sleep \"$@\" &\n"
        "sleep_child=$!\n"
        "set +m\n"
        "case \"${1:-}\" in\n"
        "  2|3|5|20|180)\n"
        "    wrapper_pgid=$(ps -p \"$$\" -o pgid= | tr -d '[:space:]')\n"
        "    child_pgid=$(ps -p \"${sleep_child}\" -o pgid= | tr -d '[:space:]')\n"
        "    printf '%s %s\\n%s %s\\n' \"$$\" \"${wrapper_pgid}\" "
            "\"${sleep_child}\" \"${child_pgid}\" >> '" +
            sleep_pid_file.string() + "'\n"
        "    ;;\n"
        "esac\n"
        "stop_sleep() {\n"
        "  kill -TERM -- \"-${sleep_child}\" >/dev/null 2>&1 || true\n"
        "  wait \"${sleep_child}\" 2>/dev/null || true\n"
        "  exit 0\n"
        "}\n"
        "trap stop_sleep TERM INT\n"
        "wait \"${sleep_child}\"\n");
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap 'exit 0' TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(runtime.video_translator, "#!/bin/sh\nexit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-watchdog-reap");
    const char* inherited_path = std::getenv("PATH");
    const std::string fixture_path =
        dir.string() + ":" + (inherited_path == nullptr ? "" : inherited_path);
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {"PATH=" + fixture_path},
        std::chrono::seconds(5));

    std::vector<std::pair<int, int>> recorded_sleep_processes;
    std::vector<std::pair<int, int>> leaked_sleep_processes;
    std::ifstream sleep_pids(sleep_pid_file);
    int sleep_pid = 0;
    int sleep_process_group = 0;
    while (sleep_pids >> sleep_pid >> sleep_process_group) {
        recorded_sleep_processes.emplace_back(sleep_pid, sleep_process_group);
        if (process_exists(sleep_pid) || process_group_exists(sleep_process_group)) {
            leaked_sleep_processes.emplace_back(sleep_pid, sleep_process_group);
        }
    }

    for (const auto& [pid, process_group] : leaked_sleep_processes) {
        if (pid == process_group && process_group > 1) {
            (void)kill(-process_group, SIGKILL);
        } else if (pid > 1) {
            (void)kill(pid, SIGKILL);
        }
        (void)wait_for_process_exit(pid, std::chrono::seconds(1));
    }

    expect(result.exit_code == 0,
           "normal queue drain should finish: " + result.stderr_text);
    expect(!recorded_sleep_processes.empty(),
           "watchdog fixture should record at least one timer process group");
    expect(leaked_sleep_processes.empty(),
           "queue drain must confirm cancelled watchdog groups are gone before returning");
}

void test_queue_drain_cleanup_failure_overrides_a_successful_worker_exit() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path watchdog_pid_file = dir / "watchdog.pid";
    const fs::path worker_succeeded = dir / "worker-succeeded";
    const fs::path release_succeeded = dir / "release-succeeded";
    const fs::path fake_sleep = dir / "sleep";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        fake_sleep,
        "#!/bin/bash\n"
        "if [ \"${1:-}\" = 2 ]; then\n"
        "  printf '%s\\n' \"${PPID}\" > '" + watchdog_pid_file.string() + "'\n"
        "  exec /bin/sleep 20\n"
        "fi\n"
        "exec /bin/sleep \"$@\"\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/bash\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  : > '" + worker_succeeded.string() + "'\n"
        "  exit 0\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  for ignored in $(seq 1 200); do\n"
        "    [ -s '" + watchdog_pid_file.string() + "' ] && break\n"
        "    /bin/sleep 0.005\n"
        "  done\n"
        "  [ -s '" + watchdog_pid_file.string() + "' ] || exit 9\n"
        "  : > '" + release_succeeded.string() + "'\n"
        "  exit 0\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-cleanup-failure");
    const char* inherited_path = std::getenv("PATH");
    const std::string fixture_path = dir.string() + ":" +
        (inherited_path == nullptr ? "" : inherited_path);
    const std::string kill_function =
        "BASH_FUNC_kill%%=() { "
        "local target=\"${@: -1}\"; "
        "local watchdog_pid=\"\"; "
        "if [ -s \"${WATCHDOG_PID_FILE}\" ]; then "
        "watchdog_pid=$(cat \"${WATCHDOG_PID_FILE}\"); fi; "
        "if { [ \"${target}\" = \"${watchdog_pid}\" ] || "
        "[ \"${target}\" = \"-${watchdog_pid}\" ]; } && "
        "{ [ \"${1}\" = -TERM ] || [ \"${1}\" = -KILL ]; }; then "
        "return 0; fi; builtin kill \"$@\"; }";
    const vt::ProcessResult result =
        run_script_vector_with_environment_and_deadline(
            args,
            {
                "PATH=" + fixture_path,
                "WATCHDOG_PID_FILE=" + watchdog_pid_file.string(),
                kill_function,
            },
            std::chrono::seconds(5));

    int watchdog_pid = 0;
    std::ifstream watchdog_pid_stream(watchdog_pid_file);
    watchdog_pid_stream >> watchdog_pid;
    if (watchdog_pid > 1) {
        (void)kill(-watchdog_pid, SIGKILL);
        (void)kill(watchdog_pid, SIGKILL);
        (void)wait_for_process_exit(watchdog_pid, std::chrono::seconds(1));
    }

    expect(fs::exists(worker_succeeded),
           "cleanup failure fixture requires a successful queue worker");
    expect(fs::exists(release_succeeded),
           "cleanup failure fixture requires successful lease release");
    expect(watchdog_pid > 1,
           "cleanup failure fixture should identify the isolated watchdog");
    expect(result.exit_code == 70,
           "watchdog cleanup failure must override successful work with status 70");
}

void test_queue_drain_reuses_healthy_external_server_without_stopping_it() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        "printf 'llama-server|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-external");
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0,
           "queue drain should reuse a healthy endpoint: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    expect(log.find("llama-server|") == std::string::npos,
           "runner must not start or signal an externally owned llama server");
    expect(count_occurrences(log, "video-translator|queue-worker") == 1,
           "external-server drain should still start exactly one worker");
}

void test_queue_drain_bounds_an_unresponsive_health_endpoint() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    StalledHttpServer server;
    runtime.curl = "/usr/bin/curl";
    write_executable(runtime.llama_server, "#!/bin/sh\nexit 19\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-stalled-health");
    const auto port = std::find(args.begin(), args.end(), "--port");
    expect(port != args.end() && std::next(port) != args.end(),
           "runtime args should include a configurable port");
    *std::next(port) = std::to_string(server.port());

    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_CURL_CONNECT_TIMEOUT_SECONDS=0.1",
            "VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS=0.2",
            "VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS=1",
        },
        std::chrono::seconds(3));

    expect(result.exit_code != 0,
           "an unresponsive health endpoint should fail instead of hanging");
    expect(!result.stderr_text.empty(),
           "bounded health failure should retain a diagnostic for the operator");
}

void test_owned_llama_readiness_uses_one_strict_wall_deadline() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path healthy_probe_started = dir / "health-probe-started";
    const fs::path initial_probe = dir / "initial-probe";
    const fs::path llama_started = dir / "llama-started";
    const fs::path llama_stopped = dir / "llama-stopped";
    const fs::path llama_pid_file = dir / "llama.pid";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "if [ ! -f '" + initial_probe.string() + "' ]; then\n"
        "  : > '" + initial_probe.string() + "'\n"
        "  exit 22\n"
        "fi\n"
        "for ignored in $(seq 1 100); do\n"
        "  [ -f '" + llama_started.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -f '" + llama_started.string() + "' ] || exit 22\n"
        ": > '" + healthy_probe_started.string() + "'\n"
        "sleep 5\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + llama_pid_file.string() + "'\n"
        ": > '" + llama_started.string() + "'\n"
        "trap \"touch '" + llama_stopped.string() + "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(runtime.video_translator, "#!/bin/sh\nexit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-readiness-wall-deadline");
    fs::path script = source_dir() / "scripts" / "run.sh";
    vt::CommandSpec command;
    command.executable = "/usr/bin/env";
    command.args = {
        "VIDEO_TRANSLATOR_CURL_CONNECT_TIMEOUT_SECONDS=1",
        "VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS=5",
        "VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS=1",
        "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1",
        "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.2",
        "/bin/bash",
        script.string(),
    };
    command.args.insert(command.args.end(), args.begin(), args.end());

    const auto started_at = std::chrono::steady_clock::now();
    bool cancelled_by_test_deadline = false;
    vt::ProcessResult result;
    try {
        const auto outer_deadline = started_at + std::chrono::seconds(3);
        result = vt::run_process(command, [&]() {
            return std::chrono::steady_clock::now() >= outer_deadline;
        });
    } catch (const std::exception&) {
        cancelled_by_test_deadline = true;
    }
    const auto elapsed = std::chrono::steady_clock::now() - started_at;

    int llama_pid = 0;
    if (fs::exists(llama_pid_file)) {
        llama_pid = std::stoi(read_file(llama_pid_file));
        if (process_exists(llama_pid)) {
            (void)kill(-llama_pid, SIGKILL);
            (void)wait_for_process_exit(llama_pid, std::chrono::seconds(1));
        }
    }

    expect(!cancelled_by_test_deadline,
           "readiness must finish before its independent three-second test deadline");
    expect(result.exit_code != 0,
           "a live but unhealthy owned llama server should fail readiness");
    expect(fs::exists(healthy_probe_started),
           "fixture should reach the live owned-server readiness probe");
    expect(elapsed < std::chrono::milliseconds(1800),
           "the one-second readiness deadline must bound the whole probe sequence");
    expect(fs::exists(llama_stopped),
           "readiness timeout should still clean up the owned llama server");
}

void test_terminated_queue_drain_reaps_a_live_readiness_probe_group() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path llama_started = dir / "llama-started";
    const fs::path llama_pid_file = dir / "llama.pid";
    const fs::path probe_group_file = dir / "probe.pgid";
    const fs::path curl_pid_file = dir / "curl.pid";
    const fs::path leaked_probe = dir / "leaked-probe";
    const fs::path leaked_curl = dir / "leaked-curl";
    const fs::path runner_missed_deadline = dir / "runner-missed-deadline";
    write_executable(
        runtime.curl,
        "#!/bin/bash\n"
        "[ -f '" + llama_started.string() + "' ] || exit 22\n"
        "printf '%s\\n' \"$$\" > '" + curl_pid_file.string() + "'\n"
        "ps -p \"$$\" -o pgid= | tr -d '[:space:]' > '" +
            probe_group_file.string() + "'\n"
        "trap '' TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + llama_pid_file.string() + "'\n"
        ": > '" + llama_started.string() + "'\n"
        "trap '' TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(runtime.video_translator, "#!/bin/sh\nexit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-live-readiness-probe");
    std::string runner_command =
        "VIDEO_TRANSLATOR_CURL_MAX_TIME_SECONDS=10 "
        "VIDEO_TRANSLATOR_LLAMA_READY_TIMEOUT_SECONDS=20 "
        "VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS=0.2 "
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.2 "
        "VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS=3 " +
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "readiness-shutdown-controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n"
        "set -m\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "set +m\n"
        "for ignored in $(seq 1 400); do\n"
        "  [ -s '" + curl_pid_file.string() + "' ] && [ -s '" +
            probe_group_file.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -s '" + curl_pid_file.string() + "' ]\n"
        "[ -s '" + probe_group_file.string() + "' ]\n"
        "kill -TERM -- \"-${runner_pid}\"\n"
        "for ignored in $(seq 1 250); do\n"
        "  kill -0 \"${runner_pid}\" >/dev/null 2>&1 || break\n"
        "  sleep 0.01\n"
        "done\n"
        "if kill -0 \"${runner_pid}\" >/dev/null 2>&1; then\n"
        "  : > '" + runner_missed_deadline.string() + "'\n"
        "  kill -KILL -- \"-${runner_pid}\" >/dev/null 2>&1 || true\n"
        "fi\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "set -e\n"
        "probe_group=$(cat '" + probe_group_file.string() + "')\n"
        "curl_pid=$(cat '" + curl_pid_file.string() + "')\n"
        "if kill -0 \"${probe_group}\" >/dev/null 2>&1; then : > '" +
            leaked_probe.string() + "'; fi\n"
        "if kill -0 \"${curl_pid}\" >/dev/null 2>&1; then : > '" +
            leaked_curl.string() + "'; fi\n"
        "kill -KILL -- \"-${probe_group}\" >/dev/null 2>&1 || true\n"
        "llama_pid=$(cat '" + llama_pid_file.string() + "')\n"
        "kill -KILL -- \"-${llama_pid}\" >/dev/null 2>&1 || true\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = run_command_with_deadline(
        command,
        std::chrono::seconds(8),
        "live-readiness shutdown controller");

    expect(result.exit_code == 0,
           "live-readiness shutdown controller should complete: " +
               result.stderr_text);
    expect(!fs::exists(runner_missed_deadline),
           "queue-drain shutdown should settle inside the outer grace while a probe is live");
    expect(!fs::exists(leaked_probe),
           "queue-drain shutdown must reap the isolated readiness probe group");
    expect(!fs::exists(leaked_curl),
           "queue-drain shutdown must kill the long-running curl probe");
}

void test_batch_cleanup_rejects_corrupt_process_group_records_before_kill() {
    const std::vector<std::string> unsafe_records{"0", "1", "text"};
    for (const std::string& unsafe_record : unsafe_records) {
        fs::path dir = make_case_dir() / unsafe_record;
        fs::create_directories(dir);
        FakeRuntime runtime = make_fake_runtime(dir);
        const fs::path video_dir = dir / "videos";
        const fs::path video = video_dir / "clip.mp4";
        const fs::path pipeline = dir / "fake-pipeline.sh";
        const fs::path kill_log = dir / "kill.log";
        const fs::path bash_env = dir / "bash-env.sh";
        write_file(video, "fake mp4");
        write_executable(
            pipeline,
            "#!/bin/bash\n"
            "pid_file=\n"
            "while [ \"$#\" -gt 0 ]; do\n"
            "  case \"$1\" in\n"
            "    --server-pid-file) pid_file=\"$2\"; shift 2 ;;\n"
            "    *) shift ;;\n"
            "  esac\n"
            "done\n"
            "printf '%s\\n' '" + unsafe_record + "' > \"${pid_file}\"\n"
            "exit 0\n");
        write_file(
            bash_env,
            "kill() {\n"
            "  printf '%s\\n' \"$*\" >> '" + kill_log.string() + "'\n"
            "  return 1\n"
            "}\n");

        std::vector<std::string> args = runtime_args(runtime);
        args.insert(args.end(), {
            "--pipeline-script", pipeline.string(),
            "--no-interactive", "--plain", "--dir", video_dir.string(),
        });
        const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
            args,
            {
                "BASH_ENV=" + bash_env.string(),
                "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.01",
                "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.01",
            },
            std::chrono::seconds(2));

        expect(result.exit_code == 0,
               "corrupt batch ownership should be discarded without failing the batch");
        const std::string calls = fs::exists(kill_log) ? read_file(kill_log) : "";
        expect(calls.find("-- -" + unsafe_record) == std::string::npos,
               "corrupt record " + unsafe_record +
                   " must be rejected before any negative kill target is used");
    }
}

void test_batch_cleanup_rejects_stale_reused_process_identity() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path video_dir = dir / "videos";
    const fs::path video = video_dir / "clip.mp4";
    const fs::path pipeline = dir / "stale-ownership-pipeline.sh";
    const fs::path sentinel = dir / "unrelated-process.sh";
    const fs::path sentinel_pid_file = dir / "unrelated.pid";
    const fs::path sentinel_signalled = dir / "unrelated-signalled";
    write_file(video, "fake mp4");
    write_executable(
        sentinel,
        "#!/bin/bash\n"
        "trap '' HUP\n"
        "trap \"touch '" + sentinel_signalled.string() + "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        pipeline,
        "#!/bin/bash\n"
        "pid_file=\n"
        "ownership_token=\n"
        "while [ \"$#\" -gt 0 ]; do\n"
        "  case \"$1\" in\n"
        "    --server-pid-file) pid_file=\"$2\"; shift 2 ;;\n"
        "    --server-ownership-token) ownership_token=\"$2\"; shift 2 ;;\n"
        "    *) shift ;;\n"
        "  esac\n"
        "done\n"
        "set -m\n"
        "'" + sentinel.string() + "' >/dev/null 2>&1 &\n"
        "sentinel_pid=$!\n"
        "set +m\n"
        "printf '%s\\n' \"${sentinel_pid}\" > '" + sentinel_pid_file.string() + "'\n"
        "printf '%s\\n' \"${sentinel_pid}\" > \"${pid_file}\"\n"
        "printf 'version=1\\ntoken=%s\\npid=%s\\npgid=%s\\nidentity=definitely-stale\\ncommand=definitely-stale\\n' "
            "\"${ownership_token}\" \"${sentinel_pid}\" \"${sentinel_pid}\" "
            "> \"${pid_file}.ownership\"\n"
        "exit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.insert(args.end(), {
        "--pipeline-script", pipeline.string(),
        "--no-interactive", "--plain", "--dir", video_dir.string(),
    });
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.05",
            "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.05",
        },
        std::chrono::seconds(3));

    expect(fs::exists(sentinel_pid_file),
           "stale ownership fixture should record the unrelated process");
    const int sentinel_pid = std::stoi(read_file(sentinel_pid_file));
    const bool unrelated_was_signalled = fs::exists(sentinel_signalled);
    const bool unrelated_survived = process_exists(sentinel_pid);
    if (unrelated_survived) {
        (void)kill(-sentinel_pid, SIGKILL);
        (void)wait_for_process_exit(sentinel_pid, std::chrono::seconds(1));
    }

    expect(result.exit_code == 0,
           "stale batch ownership should be removed without failing the batch");
    expect(!unrelated_was_signalled,
           "a reused process group with a mismatched identity must not be signalled");
    expect(unrelated_survived,
           "stale ownership cleanup must leave the unrelated process running");
}

void test_batch_cleanup_stops_only_the_server_bound_to_its_ownership_record() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path video_dir = dir / "videos";
    const fs::path video = video_dir / "clip.mp4";
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path llama_pid_file = dir / "llama.pid";
    const fs::path llama_stopped = dir / "llama-stopped";
    write_file(video, "fake mp4");
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + llama_pid_file.string() + "'\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap \"touch '" + llama_stopped.string() + "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(runtime.video_translator, "#!/bin/sh\nexit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.insert(args.end(), {
        "--no-interactive", "--plain", "--dir", video_dir.string(),
    });
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1",
            "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.2",
        },
        std::chrono::seconds(4));

    expect(result.exit_code == 0,
           "batch should finish after cleaning its authenticated shared server: " +
               result.stderr_text);
    expect(fs::exists(llama_pid_file),
           "authenticated batch fixture should record its owned llama leader");
    const int llama_pid = std::stoi(read_file(llama_pid_file));
    const bool llama_exited = wait_for_process_exit(llama_pid, std::chrono::seconds(1));
    if (!llama_exited) {
        (void)kill(-llama_pid, SIGKILL);
        (void)wait_for_process_exit(llama_pid, std::chrono::seconds(1));
    }
    expect(fs::exists(llama_stopped),
           "valid PID, PGID, token, identity, and command ownership should permit TERM");
    expect(llama_exited,
           "authenticated batch llama process group should be gone after cleanup");
    const fs::path ownership_base =
        runtime.workspace / "_batch" / "llama-server-19090.pid";
    expect(!fs::exists(ownership_base) && !fs::exists(ownership_base.string() + ".ownership"),
           "successful batch cleanup should remove both ownership records");
}

void test_queue_drain_rejects_shutdown_deadlines_outside_manager_grace() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-unsafe-deadlines");
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS=16",
            "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS=20",
        },
        std::chrono::seconds(2));

    expect(result.exit_code != 0,
           "queue drain must reject inner shutdown deadlines beyond its outer grace");
    expect(result.stderr_text.find("shutdown deadline") != std::string::npos,
           "unsafe deadline rejection should explain the violated shutdown contract");
    const std::string log = fs::exists(tool_log) ? read_file(tool_log) : "";
    expect(log.find("queue-worker") == std::string::npos,
           "unsafe cleanup configuration must fail before starting owned processes");
}

void test_queue_drain_accounts_for_live_readiness_cleanup_in_outer_grace() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-unsafe-readiness-deadlines");
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS=4",
            "VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS=0.1",
            "VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS=0.1",
            "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS=0.1",
            "VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS=0.1",
            "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1",
            "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=1",
        },
        std::chrono::seconds(2));

    expect(result.exit_code != 0,
           "queue drain must budget live-probe cleanup beneath manager grace");
    expect(result.stderr_text.find("shutdown deadline") != std::string::npos,
           "readiness cleanup budget rejection should explain the outer deadline");
    const std::string log = fs::exists(tool_log) ? read_file(tool_log) : "";
    expect(log.find("queue-worker") == std::string::npos,
           "unsafe readiness cleanup deadlines must fail before owned processes start");
}

void test_queue_drain_kills_and_reaps_a_term_ignoring_owned_llama_group() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path leader_pid_file = dir / "llama-leader.pid";
    const fs::path descendant_pid_file = dir / "llama-descendant.pid";
    const fs::path descendant = dir / "llama-descendant";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        descendant,
        "#!/bin/bash\n"
        "trap '' TERM INT\n"
        "while :; do :; done\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + leader_pid_file.string() + "'\n"
        "trap '' TERM INT\n"
        "'" + descendant.string() + "' &\n"
        "descendant_pid=$!\n"
        "printf '%s\\n' \"${descendant_pid}\" > '" + descendant_pid_file.string() + "'\n"
        ": > '" + healthy_marker.string() + "'\n"
        "wait\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-term-ignoring-llama");
    const vt::ProcessResult result = run_script_vector_with_environment_and_deadline(
        args,
        {
            "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1",
            "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.5",
        },
        std::chrono::seconds(3));

    expect(result.exit_code == 0,
           "queue drain should finish after killing its TERM-ignoring llama group: " +
               result.stderr_text);
    expect(fs::exists(leader_pid_file) && fs::exists(descendant_pid_file),
           "owned llama fixture should record its complete process tree");
    const int leader_pid = std::stoi(read_file(leader_pid_file));
    const int descendant_pid = std::stoi(read_file(descendant_pid_file));
    expect(wait_for_process_exit(leader_pid, std::chrono::seconds(1)),
           "owned llama leader should be reaped after KILL escalation");
    expect(wait_for_process_exit(descendant_pid, std::chrono::seconds(1)),
           "owned llama descendant should not survive group cleanup");
}

void test_terminated_queue_drain_stops_worker_before_releasing_lease() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path worker_marker = dir / "worker-started";
    const fs::path queue_file = runtime.workspace / "_queue" / "queue.sqlite";
    const fs::path checkpoint = runtime.workspace / "job" / "checkpoint.jsonl";
    write_file(queue_file, "queue stays");
    write_file(checkpoint, "checkpoint stays");
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/sh\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap \"printf 'server-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  : > '" + worker_marker.string() + "'\n"
        "  trap \"printf 'worker-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "  while :; do sleep 1; done\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  printf 'lease-released\\n' >> '" + tool_log.string() + "'\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-interrupted");
    std::string runner_command =
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "for ignored in $(seq 1 200); do\n"
        "  [ -f '" + worker_marker.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -f '" + worker_marker.string() + "' ]\n"
        "kill -TERM \"${runner_pid}\"\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0,
           "termination controller should complete: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    const std::size_t worker_stopped = log.find("worker-stopped");
    const std::size_t release_called =
        log.find("video-translator|queue-release-worker");
    const std::size_t server_stopped = log.find("server-stopped");
    expect(worker_stopped != std::string::npos,
           "termination should stop the active queue worker");
    expect(release_called != std::string::npos && worker_stopped < release_called,
           "termination should stop the worker before releasing its lease");
    expect(server_stopped != std::string::npos && release_called < server_stopped,
           "termination should release leases before stopping its llama server");
    expect(read_file(queue_file) == "queue stays",
           "termination must preserve the persistent queue");
    expect(read_file(checkpoint) == "checkpoint stays",
           "termination must preserve pipeline checkpoints");
}

void test_terminated_queue_drain_waits_for_worker_descendants_before_release() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path worker_marker = dir / "worker-started";
    const fs::path descendant_pid_file = dir / "descendant.pid";
    const fs::path release_marker = dir / "release-started";
    const fs::path descendant = dir / "long-lived-descendant";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        descendant,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + descendant_pid_file.string() + "'\n"
        "trap \"printf 'descendant-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "wrote_after_release=0\n"
        "while :; do\n"
        "  if [ \"${wrote_after_release}\" -eq 0 ] && [ -f '" +
            release_marker.string() + "' ]; then\n"
        "    printf 'descendant-ran-after-release\\n' >> '" + tool_log.string() + "'\n"
        "    wrote_after_release=1\n"
        "  fi\n"
        "done\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/bash\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  '" + descendant.string() + "' >/dev/null 2>&1 &\n"
        "  : > '" + worker_marker.string() + "'\n"
        "  trap \"printf 'worker-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "  wait\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  : > '" + release_marker.string() + "'\n"
        "  descendant_pid=$(cat '" + descendant_pid_file.string() + "')\n"
        "  if kill -0 \"${descendant_pid}\" >/dev/null 2>&1; then\n"
        "    printf 'release-with-live-descendant\\n' >> '" + tool_log.string() + "'\n"
        "  fi\n"
        "  printf 'lease-released\\n' >> '" + tool_log.string() + "'\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-descendant");
    std::string runner_command =
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "descendant-controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "for ignored in $(seq 1 200); do\n"
        "  [ -f '" + descendant_pid_file.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -f '" + descendant_pid_file.string() + "' ]\n"
        "kill -TERM \"${runner_pid}\"\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "descendant_pid=$(cat '" + descendant_pid_file.string() + "')\n"
        "if kill -0 \"${descendant_pid}\" >/dev/null 2>&1; then\n"
        "  kill -TERM \"${descendant_pid}\" >/dev/null 2>&1\n"
        "  for ignored in $(seq 1 200); do\n"
        "    kill -0 \"${descendant_pid}\" >/dev/null 2>&1 || break\n"
        "    sleep 0.01\n"
        "  done\n"
        "  kill -KILL \"${descendant_pid}\" >/dev/null 2>&1 || true\n"
        "fi\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0,
           "descendant controller should complete: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    const std::size_t descendant_stopped = log.find("descendant-stopped");
    const std::size_t release_called = log.find("lease-released");
    expect(descendant_stopped != std::string::npos,
           "termination should stop the worker's long-lived descendant");
    expect(release_called != std::string::npos && descendant_stopped < release_called,
           "termination should wait for descendants before releasing the lease");
    expect(log.find("release-with-live-descendant") == std::string::npos,
           "lease release must not race a live worker descendant");
    expect(log.find("descendant-ran-after-release") == std::string::npos,
           "worker descendants must not continue after lease release begins");
}

void test_terminated_queue_drain_bounds_term_ignoring_leader_shutdown() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path worker_pid_file = dir / "term-ignoring-worker.pid";
    write_healthy_llamacpp_curl(runtime.curl);
    write_executable(
        runtime.video_translator,
        "#!/bin/bash\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  printf '%s\\n' \"$$\" > '" + worker_pid_file.string() + "'\n"
        "  trap '' TERM\n"
        "  while :; do :; done\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  printf 'lease-released\\n' >> '" + tool_log.string() + "'\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-term-ignoring");
    std::string runner_command =
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "term-ignoring-controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "for ignored in $(seq 1 200); do\n"
        "  [ -f '" + worker_pid_file.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -f '" + worker_pid_file.string() + "' ]\n"
        "kill -TERM \"${runner_pid}\"\n"
        "for ignored in $(seq 1 700); do\n"
        "  kill -0 \"${runner_pid}\" >/dev/null 2>&1 || break\n"
        "  sleep 0.01\n"
        "done\n"
        "if kill -0 \"${runner_pid}\" >/dev/null 2>&1; then\n"
        "  printf 'cleanup-deadline-missed\\n' >> '" + tool_log.string() + "'\n"
        "  worker_pid=$(cat '" + worker_pid_file.string() + "')\n"
        "  kill -KILL -- \"-${worker_pid}\" >/dev/null 2>&1 || true\n"
        "fi\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = vt::run_process(command);

    expect(result.exit_code == 0,
           "TERM-ignoring controller should complete: " + result.stderr_text);
    const std::string log = read_file(tool_log);
    expect(log.find("cleanup-deadline-missed") == std::string::npos,
           "queue cleanup should bound a TERM-ignoring worker leader");
    expect(log.find("lease-released") != std::string::npos,
           "bounded cleanup should release the stopped worker's lease");
}

void test_terminated_queue_drain_bounds_a_stuck_lease_release_before_llama_cleanup() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path tool_log = dir / "tools.log";
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path worker_marker = dir / "worker-started";
    const fs::path release_pid_file = dir / "release.pid";
    const fs::path llama_pid_file = dir / "llama.pid";
    const fs::path cleanup_missed = dir / "cleanup-deadline-missed";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + llama_pid_file.string() + "'\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap \"printf 'server-stopped\\n' >> '" + tool_log.string() +
            "'; exit 0\" TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/bash\n"
        "printf 'video-translator|%s\\n' \"$*\" >> '" + tool_log.string() + "'\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  : > '" + worker_marker.string() + "'\n"
        "  trap 'exit 0' TERM INT\n"
        "  while :; do sleep 1; done\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  printf '%s\\n' \"$$\" > '" + release_pid_file.string() + "'\n"
        "  trap '' TERM INT\n"
        "  while :; do :; done\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-stuck-release");
    std::string runner_command =
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1 " +
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "stuck-release-controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "for ignored in $(seq 1 200); do\n"
        "  [ -f '" + worker_marker.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -f '" + worker_marker.string() + "' ]\n"
        "kill -TERM \"${runner_pid}\"\n"
        "for ignored in $(seq 1 150); do\n"
        "  kill -0 \"${runner_pid}\" >/dev/null 2>&1 || break\n"
        "  sleep 0.01\n"
        "done\n"
        "if kill -0 \"${runner_pid}\" >/dev/null 2>&1; then\n"
        "  : > '" + cleanup_missed.string() + "'\n"
        "  if [ -s '" + release_pid_file.string() + "' ]; then\n"
        "    release_pid=$(cat '" + release_pid_file.string() + "')\n"
        "    case \"${release_pid}\" in ''|*[!0-9]*) ;; *)\n"
        "      [ \"${release_pid}\" -gt 1 ] && kill -KILL \"${release_pid}\" >/dev/null 2>&1 || true ;;\n"
        "    esac\n"
        "  fi\n"
        "fi\n"
        "for ignored in $(seq 1 200); do\n"
        "  kill -0 \"${runner_pid}\" >/dev/null 2>&1 || break\n"
        "  sleep 0.01\n"
        "done\n"
        "if kill -0 \"${runner_pid}\" >/dev/null 2>&1; then\n"
        "  if [ -s '" + llama_pid_file.string() + "' ]; then\n"
        "    llama_pid=$(cat '" + llama_pid_file.string() + "')\n"
        "    case \"${llama_pid}\" in ''|*[!0-9]*) ;; *)\n"
        "      [ \"${llama_pid}\" -gt 1 ] && kill -KILL -- \"-${llama_pid}\" >/dev/null 2>&1 || true\n"
        "      [ \"${llama_pid}\" -gt 1 ] && kill -KILL \"${llama_pid}\" >/dev/null 2>&1 || true ;;\n"
        "    esac\n"
        "  fi\n"
        "  kill -KILL \"${runner_pid}\" >/dev/null 2>&1 || true\n"
        "fi\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = run_command_with_deadline(
        command,
        std::chrono::seconds(6),
        "stuck-release controller");

    expect(result.exit_code == 0,
           "stuck-release controller should complete: " + result.stderr_text);
    expect(!fs::exists(cleanup_missed),
           "lease release must have its own deadline before owned llama cleanup");
    expect(read_file(tool_log).find("server-stopped") != std::string::npos,
           "bounded lease release should still reach owned llama cleanup");
}

void test_repeated_group_terms_cannot_abandon_queue_drain_cleanup() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path healthy_marker = dir / "llama-healthy";
    const fs::path child_program = dir / "stubborn-child";
    const fs::path worker_pid_file = dir / "worker.pid";
    const fs::path worker_child_pid_file = dir / "worker-child.pid";
    const fs::path release_pid_file = dir / "release.pid";
    const fs::path release_child_pid_file = dir / "release-child.pid";
    const fs::path llama_pid_file = dir / "llama.pid";
    const fs::path llama_child_pid_file = dir / "llama-child.pid";
    const fs::path release_started = dir / "release-started";
    const fs::path runner_missed_deadline = dir / "runner-missed-deadline";
    const fs::path leaked_worker = dir / "leaked-worker";
    const fs::path leaked_worker_child = dir / "leaked-worker-child";
    const fs::path leaked_release = dir / "leaked-release";
    const fs::path leaked_release_child = dir / "leaked-release-child";
    const fs::path leaked_llama = dir / "leaked-llama";
    const fs::path leaked_llama_child = dir / "leaked-llama-child";
    write_executable(
        runtime.curl,
        "#!/bin/sh\n"
        "[ -f '" + healthy_marker.string() + "' ] || exit 22\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '{\"data\":[{\"id\":\"qwen3.8-27b-local\"}]}\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(
        child_program,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > \"$1\"\n"
        "trap '' TERM INT\n"
        "while :; do sleep 1; done\n");
    write_executable(
        runtime.llama_server,
        "#!/bin/bash\n"
        "printf '%s\\n' \"$$\" > '" + llama_pid_file.string() + "'\n"
        "'" + child_program.string() + "' '" + llama_child_pid_file.string() +
            "' &\n"
        ": > '" + healthy_marker.string() + "'\n"
        "trap '' TERM INT\n"
        "wait\n");
    write_executable(
        runtime.video_translator,
        "#!/bin/bash\n"
        "if [ \"$1\" = queue-worker ]; then\n"
        "  printf '%s\\n' \"$$\" > '" + worker_pid_file.string() + "'\n"
        "  '" + child_program.string() + "' '" + worker_child_pid_file.string() +
            "' &\n"
        "  trap '' TERM INT\n"
        "  wait\n"
        "fi\n"
        "if [ \"$1\" = queue-release-worker ]; then\n"
        "  printf '%s\\n' \"$$\" > '" + release_pid_file.string() + "'\n"
        "  '" + child_program.string() + "' '" + release_child_pid_file.string() +
            "' &\n"
        "  : > '" + release_started.string() + "'\n"
        "  trap '' TERM INT\n"
        "  wait\n"
        "fi\n"
        "exit 0\n");

    std::vector<std::string> args = mode_runtime_args("queue-drain", runtime);
    args.push_back("--worker-id");
    args.push_back("web-repeated-terms");
    std::string runner_command =
        "VIDEO_TRANSLATOR_QUEUE_WORKER_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_QUEUE_WORKER_KILL_WAIT_SECONDS=0.2 "
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TIMEOUT_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_QUEUE_RELEASE_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_OWNED_PROCESS_TERM_GRACE_SECONDS=0.1 "
        "VIDEO_TRANSLATOR_OWNED_PROCESS_KILL_WAIT_SECONDS=0.2 "
        "VIDEO_TRANSLATOR_RUNNER_OUTER_GRACE_SECONDS=3 " +
        shell_quote((source_dir() / "scripts" / "run.sh").string());
    for (const std::string& arg : args) {
        runner_command += " " + shell_quote(arg);
    }
    const fs::path controller = dir / "reentrant-cleanup-controller.sh";
    write_executable(
        controller,
        "#!/bin/bash\n"
        "set -e\n"
        "set -m\n" + runner_command + " &\n"
        "runner_pid=$!\n"
        "set +m\n"
        "for ignored in $(seq 1 400); do\n"
        "  [ -s '" + worker_child_pid_file.string() + "' ] && [ -s '" +
            llama_child_pid_file.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -s '" + worker_child_pid_file.string() + "' ]\n"
        "[ -s '" + llama_child_pid_file.string() + "' ]\n"
        "kill -TERM -- \"-${runner_pid}\"\n"
        "for ignored in $(seq 1 400); do\n"
        "  [ -s '" + release_child_pid_file.string() + "' ] && [ -f '" +
            release_started.string() + "' ] && break\n"
        "  sleep 0.01\n"
        "done\n"
        "[ -s '" + release_child_pid_file.string() + "' ]\n"
        "kill -TERM -- \"-${runner_pid}\" >/dev/null 2>&1 || true\n"
        "kill -TERM -- \"-${runner_pid}\" >/dev/null 2>&1 || true\n"
        "for ignored in $(seq 1 350); do\n"
        "  kill -0 \"${runner_pid}\" >/dev/null 2>&1 || break\n"
        "  sleep 0.01\n"
        "done\n"
        "if kill -0 \"${runner_pid}\" >/dev/null 2>&1; then\n"
        "  : > '" + runner_missed_deadline.string() + "'\n"
        "  kill -KILL -- \"-${runner_pid}\" >/dev/null 2>&1 || true\n"
        "fi\n"
        "set +e\n"
        "wait \"${runner_pid}\"\n"
        "set -e\n"
        "check_alive() {\n"
        "  pid=$(cat \"$1\")\n"
        "  if kill -0 \"${pid}\" >/dev/null 2>&1; then : > \"$2\"; fi\n"
        "  return 0\n"
        "}\n"
        "check_alive '" + worker_pid_file.string() + "' '" +
            leaked_worker.string() + "'\n"
        "check_alive '" + worker_child_pid_file.string() + "' '" +
            leaked_worker_child.string() + "'\n"
        "check_alive '" + release_pid_file.string() + "' '" +
            leaked_release.string() + "'\n"
        "check_alive '" + release_child_pid_file.string() + "' '" +
            leaked_release_child.string() + "'\n"
        "check_alive '" + llama_pid_file.string() + "' '" +
            leaked_llama.string() + "'\n"
        "check_alive '" + llama_child_pid_file.string() + "' '" +
            leaked_llama_child.string() + "'\n"
        "worker_pid=$(cat '" + worker_pid_file.string() + "')\n"
        "release_pid=$(cat '" + release_pid_file.string() + "')\n"
        "llama_pid=$(cat '" + llama_pid_file.string() + "')\n"
        "kill -KILL -- \"-${worker_pid}\" >/dev/null 2>&1 || true\n"
        "kill -KILL -- \"-${release_pid}\" >/dev/null 2>&1 || true\n"
        "kill -KILL -- \"-${llama_pid}\" >/dev/null 2>&1 || true\n"
        "exit 0\n");
    vt::CommandSpec command;
    command.executable = "/bin/bash";
    command.args = {controller.string()};
    const vt::ProcessResult result = run_command_with_deadline(
        command,
        std::chrono::seconds(9),
        "reentrant-cleanup controller");

    expect(result.exit_code == 0,
           "reentrant-cleanup controller should complete: " + result.stderr_text);
    expect(!fs::exists(runner_missed_deadline),
           "repeated TERM signals must not deadlock queue-drain shutdown");
    expect(!fs::exists(leaked_worker) && !fs::exists(leaked_worker_child),
           "manager close must leave no worker process-group members");
    expect(!fs::exists(leaked_release) && !fs::exists(leaked_release_child),
           "repeated TERM must not abandon the lease-release process group");
    expect(!fs::exists(leaked_llama) && !fs::exists(leaked_llama_child),
           "repeated TERM must not skip owned llama process-group cleanup");
}

void test_help_prints_usage() {
    vt::ProcessResult result = run_script({"--help"});

    expect(result.exit_code == 0, "--help should exit successfully");
    expect(result.stdout_text.find("Usage:") != std::string::npos,
           "help should include usage");
    expect(result.stdout_text.find("--llama-model") != std::string::npos,
           "help should include llama model option");
    expect(result.stdout_text.find("--dry-run") != std::string::npos,
           "help should include dry-run option");
    expect(result.stdout_text.find("--verbose") != std::string::npos,
           "help should include verbose output option");
    expect(result.stdout_text.find("--show-performance") != std::string::npos,
           "help should include performance summary option");
    expect(result.stdout_text.find("--plain") != std::string::npos,
           "help should include plain output option");
    expect(result.stdout_text.find("--export-ja-srt") != std::string::npos,
           "help should include Japanese SRT opt-in option");
    expect(result.stdout_text.find("--keep-workspace-audio") != std::string::npos,
           "help should include completed audio cleanup opt-out option");
    expect(result.stdout_text.find("--asr") != std::string::npos,
           "help should include ASR shorthand option");
    expect(result.stdout_text.find("--asr-backend") != std::string::npos,
           "help should include ASR backend option");
    expect(result.stdout_text.find("hf-kotoba") == std::string::npos,
           "help must not advertise the removed HF backend");
    expect(result.stdout_text.find("--hf-asr-") == std::string::npos,
           "help must not advertise removed HF options");
}

void test_obsolete_shell_wrappers_are_removed() {
    expect(!fs::exists(source_dir() / "scripts" / "run-local-pipeline.sh"),
           "run-local-pipeline.sh should be folded into run.sh");
    expect(!fs::exists(source_dir() / "scripts" / "run-kotoba-pipeline.sh"),
           "retired Kotoba wrapper should remain removed");
    expect(!fs::exists(source_dir() / "scripts" / "run-web-ui.sh"),
           "retired Python Web UI wrapper should remain removed");
    expect(!fs::exists(source_dir() / "scripts" / "run-queue-worker.sh"),
           "run-queue-worker.sh should be folded into run.sh worker");
    expect(!fs::exists(source_dir() / "scripts" / "show-performance.sh"),
           "show-performance.sh should be folded into run.sh performance");
    expect(!fs::exists(source_dir() / "scripts" / "run-local-batch.sh"),
           "run-local-batch.sh should be removed after file/folder runner unification");
    expect(!fs::exists(source_dir() / "scripts" / "run-kotoba-batch.sh"),
           "retired Kotoba batch wrapper should remain removed");
}

void test_dry_run_prints_llama_and_pipeline_commands() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator);
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run",
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
        "--translator-model", "qwen3.8-27b-local",
        "--port", "19090",
    });

    expect(result.exit_code == 0, "dry-run should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("DRY RUN") != std::string::npos,
           "dry-run output should be labeled");
    expect(result.stdout_text.find("Local Subtitle Pipeline") != std::string::npos,
           "dry-run should use the compact terminal header");
    expect(result.stdout_text.find("Input") != std::string::npos,
           "dry-run should show the input video in the summary");
    expect(result.stdout_text.find("\033[") == std::string::npos,
           "non-tty dry-run output should not include ANSI color escapes");
    expect(result.stdout_text.find("llama-server command:") != std::string::npos,
           "dry-run should print llama server command");
    expect(result.stdout_text.find("--reasoning off") != std::string::npos,
           "llama server command should disable reasoning");
    expect(result.stdout_text.find("video-translator command:") != std::string::npos,
           "dry-run should print video-translator command");
    expect(result.stdout_text.find("--translator-base-url http://127.0.0.1:19090/v1") !=
               std::string::npos,
           "pipeline command should use configured llama.cpp OpenAI base URL");
    expect(result.stdout_text.find("--whisper-model " + whisper_model.string()) !=
               std::string::npos,
           "pipeline command should include whisper model path");
    expect(result.stdout_text.find(video.string()) != std::string::npos,
           "pipeline command should include video path");
    expect(result.stdout_text.find("--export-ja-srt") == std::string::npos,
           "pipeline command should not export Japanese SRT by default");
}

void test_dry_run_can_submit_to_queue() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator);
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run",
        "--queue-submit",
        "--retranslate",
        "--queue-mode", "stage",
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "queue dry-run should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("video-translator command:") != std::string::npos,
           "queue dry-run should print video-translator command");
    expect(result.stdout_text.find("queue-submit") != std::string::npos,
           "queue dry-run should use queue-submit subcommand");
    expect(result.stdout_text.find("--retranslate") != std::string::npos &&
               result.stdout_text.find("--no-resume") != std::string::npos,
           "the runner must forward fresh retranslation to the queue");
    expect(result.stdout_text.find("--queue-mode stage") != std::string::npos,
           "queue dry-run should pass queue mode");
    expect(result.stdout_text.find("--translator-model qwen3.8-27b-local") !=
               std::string::npos,
           "the local runner should default to Qwen3.8 27B");
    expect(result.stdout_text.find("--workspace-root " + workspace.string()) !=
               std::string::npos,
           "queue dry-run should pass workspace root");
}

void test_queue_submit_forwards_managed_endpoint_policy() {
    const fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path video = dir / "managed.mp4";
    const fs::path argument_log = dir / "arguments.log";
    write_file(video, "video");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "for argument do printf '<%s>\\n' \"${argument}\"; done > '" +
            argument_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.insert(args.end(), {
        "--queue-submit",
        "--queue-mode", "whole",
        "--translator-endpoint-policy", "managed",
        video.string(),
    });
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0,
           "managed queue submission should pass through run.sh: " +
               result.stderr_text);
    expect(read_file(argument_log).find(
               "<--translator-endpoint-policy>\n<managed>") !=
               std::string::npos,
           "managed endpoint policy should remain a distinct argument pair");
}

void test_queue_submit_forwards_canonical_contract_as_distinct_arguments() {
    fs::path dir = make_case_dir();
    FakeRuntime runtime = make_fake_runtime(dir);
    const fs::path video = dir / "canonical clip.mp4";
    const fs::path argument_log = dir / "arguments.log";
    const fs::path injection_marker = dir / "must-not-exist";
    const std::string logical_input =
        (dir / "logical; touch must-not-exist; clip.mp4").string();
    write_file(video, "video");
    write_executable(
        runtime.video_translator,
        "#!/bin/sh\n"
        "for argument do printf '<%s>\\n' \"${argument}\"; done > '" +
            argument_log.string() + "'\n"
        "exit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.insert(args.end(), {
        "--queue-submit",
        "--queue-mode", "whole",
        "--containment-policy", "canonical-v1",
        "--logical-input-path", logical_input,
        "--permitted-library-root", dir.string(),
        "--permitted-library-root-device", "16777234",
        "--permitted-library-root-inode", "9007199254740993",
        "--input-device", "16777234",
        "--input-inode", "9007199254740995",
        video.string(),
    });
    const vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0,
           "strict queue submission should pass through run.sh: " + result.stderr_text);
    const std::string log = read_file(argument_log);
    expect(log.find("<--containment-policy>\n<canonical-v1>") != std::string::npos,
           "policy should remain a distinct argument pair");
    expect(log.find("<--logical-input-path>\n<" + logical_input + ">") !=
               std::string::npos,
           "logical path punctuation should remain one literal argument");
    expect(log.find("<--input-inode>\n<9007199254740995>") != std::string::npos,
           "large inode text should remain one literal argument");
    expect(log.find("<" + video.string() + ">") != std::string::npos,
           "canonical input should remain the positional execution path");
    expect(!fs::exists(injection_marker),
           "logical path punctuation must never be evaluated by the shell");
}

void test_dry_run_auto_queue_submits_when_worker_is_active() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(
        video_translator,
        "#!/bin/sh\n"
        "if [ \"$1\" = 'queue-workers' ]; then\n"
        "  printf 'active_workers 1\\nworker-a audio,asr,translate,export\\n'\n"
        "  exit 0\n"
        "fi\n"
        "exit 0\n");
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run",
        "--queue", "auto",
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "auto queue dry-run should exit successfully: " +
                                      result.stderr_text);
    expect(result.stdout_text.find("Mode") != std::string::npos,
           "auto queue dry-run should print a mode");
    expect(result.stdout_text.find("queue submit") != std::string::npos,
           "auto queue should choose queue submission when a worker is active");
    expect(result.stdout_text.find("queue-submit") != std::string::npos,
           "auto queue command should use queue-submit");
    expect(result.stdout_text.find("llama-server command:") == std::string::npos,
           "auto queue dry-run should not plan a local llama server");
}

void test_dry_run_can_scan_directory_input() {
    fs::path dir = make_case_dir();
    fs::path root = dir / "media";
    write_file(root / "needs subtitles.mp4", "mp4");
    write_file(root / "already done.mp4", "mp4");
    write_file(root / "already done.srt", "srt");
    write_file(root / "subdir" / "nested.mp4", "mp4");
    write_file(root / "ignore.txt", "text");
    FakeRuntime runtime = make_fake_runtime(dir);

    std::vector<std::string> args = runtime_args(runtime);
    args.push_back("--dry-run");
    args.push_back(root.string());
    vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0, "directory dry-run should exit successfully: " +
                                      result.stderr_text);
    expect(result.stdout_text.find("Local Batch Subtitle Pipeline") != std::string::npos,
           "directory dry-run should use the batch terminal header");
    expect(result.stdout_text.find("Total MP4 files: 3") != std::string::npos,
           "directory dry-run should count recursive MP4 files");
    expect(result.stdout_text.find("Already subtitled: 1") != std::string::npos,
           "directory dry-run should count same-stem SRT skips");
    expect(result.stdout_text.find("Pending: 2") != std::string::npos,
           "directory dry-run should count pending MP4 files");
    expect(result.stdout_text.find("Planned item 1/2") != std::string::npos,
           "directory dry-run should print planned runs");
    expect(result.stdout_text.find("needs subtitles.mp4") != std::string::npos,
           "directory dry-run should include root pending file");
    expect(result.stdout_text.find("nested.mp4") != std::string::npos,
           "directory dry-run should include nested pending file");
    expect(result.stdout_text.find("already done.mp4") == std::string::npos,
           "directory dry-run should skip files with existing SRT");
}

void test_directory_dry_run_can_submit_pending_files_to_queue() {
    fs::path dir = make_case_dir();
    fs::path root = dir / "media";
    write_file(root / "first.mp4", "mp4");
    write_file(root / "done.mp4", "mp4");
    write_file(root / "done.srt", "srt");
    write_file(root / "subdir" / "second.mp4", "mp4");
    FakeRuntime runtime = make_fake_runtime(dir);

    std::vector<std::string> args = runtime_args(runtime);
    args.push_back("--dry-run");
    args.push_back("--queue-submit");
    args.push_back("--queue-mode");
    args.push_back("stage");
    args.push_back(root.string());
    vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0, "directory queue dry-run should exit successfully: " +
                                      result.stderr_text);
    expect(result.stdout_text.find("Planned item 1/2") != std::string::npos,
           "directory queue dry-run should plan the first pending file");
    expect(result.stdout_text.find("Planned item 2/2") != std::string::npos,
           "directory queue dry-run should plan the second pending file");
    expect(result.stdout_text.find("--queue-submit") != std::string::npos,
           "directory queue dry-run should forward queue submission mode");
    expect(result.stdout_text.find("--queue-mode stage") != std::string::npos,
           "directory queue dry-run should forward queue mode");
    expect(result.stdout_text.find("done.mp4") == std::string::npos,
           "directory queue dry-run should still skip files with existing SRT");
}

void test_directory_run_skips_files_removed_after_scan() {
    fs::path dir = make_case_dir();
    fs::path root = dir / "media";
    fs::path first = root / "first.mp4";
    fs::path second = root / "second.mp4";
    fs::path pipeline_script = dir / "fake-pipeline";
    fs::path pipeline_log = dir / "pipeline.log";
    write_file(first, "mp4");
    write_file(second, "mp4");
    FakeRuntime runtime = make_fake_runtime(dir);
    write_executable(
        pipeline_script,
        "#!/bin/sh\n"
        "last=\n"
        "for arg do last=\"$arg\"; done\n"
        "printf '%s\\n' \"$last\" >> '" +
            pipeline_log.string() +
            "'\n"
            "if [ \"$last\" = '" +
            first.string() +
            "' ]; then rm -f '" +
            second.string() +
            "'; fi\n"
            "if [ ! -f \"$last\" ]; then printf 'called missing input\\n' >&2; exit 42; fi\n"
            "exit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.push_back("--queue-submit");
    args.push_back("--pipeline-script");
    args.push_back(pipeline_script.string());
    args.push_back(root.string());
    vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0, "directory run should skip vanished files: " +
                                      result.stderr_text);
    const std::string log = read_file(pipeline_log);
    expect(log.find(first.string()) != std::string::npos,
           "batch should run the file that still exists");
    expect(log.find(second.string()) == std::string::npos,
           "batch should not invoke the pipeline for a vanished file");
    expect(result.stdout_text.find("Skipping missing input MP4") != std::string::npos,
           "batch should explain that a vanished file was skipped");
}

void test_directory_run_skips_video_without_audio() {
    fs::path dir = make_case_dir();
    fs::path root = dir / "media";
    fs::path silent = root / "silent.mp4";
    fs::path spoken = root / "spoken.mp4";
    fs::path pipeline_script = dir / "fake-pipeline";
    fs::path pipeline_log = dir / "pipeline.log";
    fs::path first_probe_marker = dir / "first-probe-seen";
    write_file(silent, "silent mp4");
    write_file(spoken, "spoken mp4");
    FakeRuntime runtime = make_fake_runtime(dir);
    write_executable(
        runtime.ffmpeg,
        "#!/bin/sh\n"
        "if [ ! -f '" +
            first_probe_marker.string() +
            "' ]; then\n"
            "  : > '" +
            first_probe_marker.string() +
            "'\n"
            "  printf \"Stream map '0:a:0' matches no streams.\\n\" >&2\n"
            "  exit 1\n"
            "fi\n"
        "exit 0\n");
    write_executable(
        pipeline_script,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$@\" >> '" +
            pipeline_log.string() +
            "'\n"
            "exit 0\n");

    std::vector<std::string> args = runtime_args(runtime);
    args.push_back("--pipeline-script");
    args.push_back(pipeline_script.string());
    args.push_back(root.string());
    vt::ProcessResult result = run_script_vector(args);

    expect(result.exit_code == 0, "directory run should skip no-audio videos: " +
                                      result.stderr_text);
    const std::string log = read_file(pipeline_log);
    const bool ran_silent = log.find(silent.string()) != std::string::npos;
    const bool ran_spoken = log.find(spoken.string()) != std::string::npos;
    expect(ran_silent != ran_spoken,
           "batch should skip the first no-audio video and run the other video");
    expect(log.find("--keep-server") != std::string::npos,
           "the first processable video should start the shared server");
    expect(log.find("--no-start-server") == std::string::npos,
           "batch should not reuse a server that a skipped first item never started");
    expect(result.stdout_text.find("Skipping MP4 without an audio stream") !=
               std::string::npos,
           "batch should explain that a no-audio video was skipped");
    expect(result.stdout_text.find("No audio skipped") != std::string::npos &&
               result.stdout_text.find("No audio skipped 1") != std::string::npos,
           "batch summary should count the no-audio skip");
    expect(result.stdout_text.find("failed 0") != std::string::npos,
           "a no-audio skip should not count as a failure");
    expect(result.stdout_text.find("Action after failure") == std::string::npos,
           "a no-audio skip should not prompt for a retry action");
}

void test_dry_run_can_enable_japanese_srt_export() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator);
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run",
        "--export-ja-srt",
        "--video", video.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "dry-run should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("--export-ja-srt") != std::string::npos,
           "pipeline command should pass Japanese SRT export flag when requested");
}

void test_dry_run_can_keep_workspace_audio() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator);
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run",
        "--keep-workspace-audio",
        "--video", video.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "dry-run should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("--keep-workspace-audio") != std::string::npos,
           "pipeline command should pass audio cleanup opt-out when requested");
}

void test_asr_compatibility_accepts_whispercpp() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "model.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator);
    write_executable(ffmpeg);
    write_executable(curl);
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult result = run_script({
        "--dry-run", "--asr", "whispercpp",
        "--video", video.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(), "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "whisper compatibility input should pass");
    expect(result.stdout_text.find("--asr-backend whispercpp") != std::string::npos,
           "pipeline command should retain whispercpp identity");
}

void test_removed_kotoba_inputs_are_rejected() {
    vt::ProcessResult backend = run_script({"--asr", "kotoba", "/tmp/missing.mp4"});
    expect(backend.exit_code != 0, "removed backend must fail");
    expect(backend.stderr_text.find("unknown ASR") != std::string::npos,
           "removed backend failure should be actionable");

    vt::ProcessResult option =
        run_script({"--hf-asr-model", "removed/model", "/tmp/missing.mp4"});
    expect(option.exit_code != 0, "removed HF option must fail");
    expect(option.stderr_text.find("unknown option") != std::string::npos,
           "removed option failure should be actionable");
}

void test_removed_web_command_is_rejected() {
    vt::ProcessResult result = run_script({"web", "--dry-run"});
    expect(result.exit_code != 0, "removed web command must fail");
    expect(result.stdout_text.find("webui/server.py") == std::string::npos,
           "removed web command must not construct a Python server command");
}

void test_normal_run_hides_commands_unless_verbose() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator, "#!/bin/sh\nprintf 'fake pipeline ok\\n'\nexit 0\n");
    write_executable(ffmpeg);
    write_healthy_llamacpp_curl(curl, "qwen3.8-27b-local");
    write_executable(whisper_cli);
    write_executable(llama_server);

    vt::ProcessResult quiet = run_script({
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(quiet.exit_code == 0, "normal run should exit successfully: " + quiet.stderr_text);
    expect(quiet.stdout_text.find("Local Subtitle Pipeline") != std::string::npos,
           "normal run should use the compact terminal header");
    expect(quiet.stdout_text.find("Subtitle pipeline") != std::string::npos,
           "normal run should show the pipeline stage");
    expect(quiet.stdout_text.find("--translator-base-url") == std::string::npos,
           "normal run should hide the generated video-translator command");

    vt::ProcessResult verbose = run_script({
        "--verbose",
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(verbose.exit_code == 0, "verbose run should exit successfully: " + verbose.stderr_text);
    expect(verbose.stdout_text.find("Command") != std::string::npos,
           "verbose run should label generated commands");
    expect(verbose.stdout_text.find("--translator-base-url") != std::string::npos,
           "verbose run should print the generated video-translator command");
}

void test_health_endpoint_alone_does_not_reuse_non_llamacpp_server() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";
    fs::path pipeline_log = dir / "pipeline.log";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(
        video_translator,
        "#!/bin/sh\n"
        "printf 'pipeline called\\n' >> '" +
            pipeline_log.string() +
            "'\n"
            "exit 0\n");
    write_executable(ffmpeg);
    write_executable(
        curl,
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "  *'/health'*) printf '{\"status\":true}\\n'; exit 0 ;;\n"
        "  *'/v1/models'*) printf '<!doctype html><title>Open WebUI</title>\\n'; exit 0 ;;\n"
        "esac\n"
        "exit 22\n");
    write_executable(whisper_cli);
    write_executable(llama_server, "#!/bin/sh\nprintf 'fake llama-server started\\n'\nexit 1\n");

    vt::ProcessResult result = run_script({
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
        "--translator-model", "qwen3.8-27b-local",
    });

    expect(result.exit_code != 0,
           "run should reject a non-llama service that only exposes /health");
    expect(!fs::exists(pipeline_log),
           "pipeline should not run when /v1/models is not a llama.cpp model list");
    expect(result.stderr_text.find("llama.cpp server exited before becoming healthy") !=
               std::string::npos,
           "failure should happen while waiting for a real llama.cpp server");
}

void test_show_performance_runs_summary_after_success() {
    fs::path dir = make_case_dir();
    fs::path video = dir / "clip.mp4";
    fs::path workspace = dir / "workspace";
    fs::path video_translator = dir / "video-translator";
    fs::path ffmpeg = dir / "ffmpeg";
    fs::path curl = dir / "curl";
    fs::path whisper_cli = dir / "whisper-cli";
    fs::path whisper_model = dir / "ggml-large-v3-turbo.bin";
    fs::path llama_server = dir / "llama-server";
    fs::path llama_model = dir / "qwen3.8.gguf";
    fs::path show_performance = dir / "show-performance.sh";
    fs::path show_log = dir / "show-performance.log";

    write_file(video, "fake mp4");
    write_file(whisper_model, "fake whisper model");
    write_file(llama_model, "fake llama model");
    write_executable(video_translator, "#!/bin/sh\nprintf 'fake pipeline ok\\n'\nexit 0\n");
    write_executable(ffmpeg);
    write_healthy_llamacpp_curl(curl, "qwen3.8-27b-local");
    write_executable(whisper_cli);
    write_executable(llama_server);
    write_executable(
        show_performance,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> '" +
            show_log.string() +
            "'\n"
            "printf 'Performance Summary\\n'\n"
            "exit 0\n");

    vt::ProcessResult result = run_script({
        "--show-performance",
        "--show-performance-script", show_performance.string(),
        "--video", video.string(),
        "--workspace-root", workspace.string(),
        "--video-translator-bin", video_translator.string(),
        "--ffmpeg", ffmpeg.string(),
        "--curl", curl.string(),
        "--whisper-cli", whisper_cli.string(),
        "--whisper-model", whisper_model.string(),
        "--llama-server", llama_server.string(),
        "--llama-model", llama_model.string(),
    });

    expect(result.exit_code == 0, "run should exit successfully: " + result.stderr_text);
    expect(result.stdout_text.find("Performance Summary") != std::string::npos,
           "run should print the performance summary output");
    const std::string log = read_file(show_log);
    expect(log.find("--workspace-root " + workspace.string()) != std::string::npos,
           "summary script should receive the workspace root");
    expect(log.find("--plain") != std::string::npos,
           "summary script should inherit plain output for non-tty tests");
}

}  // namespace

int main() {
    try {
        test_preflight_reports_missing_runtime_as_one_json_document();
        test_preflight_accepts_complete_runtime_and_installed_sibling_binary();
        test_preflight_json_escapes_every_shell_representable_c0_byte();
        test_queue_drain_starts_one_server_and_one_whole_stage_worker();
        test_queue_drain_broker_reuses_a_later_compatible_endpoint();
        test_queue_drain_prefers_an_available_remote_route();
        test_queue_drain_falls_back_to_local_when_remote_is_unreachable();
        test_queue_drain_reports_exhausted_routes();
        test_preflight_skips_local_runtime_for_remote_only_routes();
        test_queue_drain_never_starts_an_incomplete_local_fallback();
        test_queue_drain_broker_starts_the_first_available_later_endpoint();
        test_queue_drain_broker_recovers_from_a_bind_race();
        test_queue_drain_broker_fails_before_worker_when_range_is_exhausted();
        test_real_queue_drain_uses_the_broker_selected_endpoint_for_a_strict_job();
        test_queue_drain_reaps_cancelled_watchdog_groups_before_returning();
        test_queue_drain_cleanup_failure_overrides_a_successful_worker_exit();
        test_queue_drain_reuses_healthy_external_server_without_stopping_it();
        test_queue_drain_bounds_an_unresponsive_health_endpoint();
        test_queue_drain_rejects_shutdown_deadlines_outside_manager_grace();
        test_queue_drain_accounts_for_live_readiness_cleanup_in_outer_grace();
        test_batch_cleanup_rejects_stale_reused_process_identity();
        test_batch_cleanup_stops_only_the_server_bound_to_its_ownership_record();
        test_batch_cleanup_rejects_corrupt_process_group_records_before_kill();
        test_owned_llama_readiness_uses_one_strict_wall_deadline();
        test_repeated_group_terms_cannot_abandon_queue_drain_cleanup();
        test_terminated_queue_drain_reaps_a_live_readiness_probe_group();
        test_queue_drain_kills_and_reaps_a_term_ignoring_owned_llama_group();
        test_terminated_queue_drain_stops_worker_before_releasing_lease();
        test_terminated_queue_drain_waits_for_worker_descendants_before_release();
        test_terminated_queue_drain_bounds_term_ignoring_leader_shutdown();
        test_terminated_queue_drain_bounds_a_stuck_lease_release_before_llama_cleanup();
        test_help_prints_usage();
        test_obsolete_shell_wrappers_are_removed();
        test_dry_run_prints_llama_and_pipeline_commands();
        test_dry_run_can_submit_to_queue();
        test_queue_submit_forwards_managed_endpoint_policy();
        test_queue_submit_forwards_canonical_contract_as_distinct_arguments();
        test_dry_run_auto_queue_submits_when_worker_is_active();
        test_dry_run_can_scan_directory_input();
        test_directory_dry_run_can_submit_pending_files_to_queue();
        test_directory_run_skips_files_removed_after_scan();
        test_directory_run_skips_video_without_audio();
        test_dry_run_can_enable_japanese_srt_export();
        test_dry_run_can_keep_workspace_audio();
        test_asr_compatibility_accepts_whispercpp();
        test_removed_kotoba_inputs_are_rejected();
        test_removed_web_command_is_rejected();
        test_normal_run_hides_commands_unless_verbose();
        test_health_endpoint_alone_does_not_reuse_non_llamacpp_server();
        test_show_performance_runs_summary_after_success();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }

    return 0;
}
