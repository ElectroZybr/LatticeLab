#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Capture::Platform {

inline std::optional<std::filesystem::path> findFfmpeg() {
    if (const char* overridePath = std::getenv("LATTICE_FFMPEG"); overridePath && *overridePath) {
        std::filesystem::path candidate(overridePath);
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        return std::nullopt;
    }
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv) return std::nullopt;
    std::stringstream dirs(pathEnv);
    for (std::string dir; std::getline(dirs, dir, ':');) {
        if (dir.empty()) continue;
        const auto candidate = std::filesystem::path(dir) / "ffmpeg";
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
    }
    return std::nullopt;
}

class PipeProcess final {
public:
    PipeProcess(const std::filesystem::path& executable, const std::vector<std::string>& args) {
        static std::once_flag sigpipeIgnored;
        std::call_once(sigpipeIgnored, [] { ::signal(SIGPIPE, SIG_IGN); });

        int inPipe[2]{-1, -1};
        int errPipe[2]{-1, -1};
        if (::pipe(inPipe) != 0) throw std::runtime_error("Failed to create stdin pipe for subprocess");
        if (::pipe(errPipe) != 0) {
            ::close(inPipe[0]);
            ::close(inPipe[1]);
            throw std::runtime_error("Failed to create stderr pipe for subprocess");
        }
        for (int fd : {inPipe[0], inPipe[1], errPipe[0], errPipe[1]}) ::fcntl(fd, F_SETFD, FD_CLOEXEC);

        const pid_t child = ::fork();
        if (child < 0) {
            for (int fd : {inPipe[0], inPipe[1], errPipe[0], errPipe[1]}) ::close(fd);
            throw std::runtime_error("Failed to fork subprocess");
        }

        if (child == 0) {
            ::setpgid(0, 0);
            ::dup2(inPipe[0], STDIN_FILENO);
            ::dup2(errPipe[1], STDERR_FILENO);
            const int nullFd = ::open("/dev/null", O_WRONLY);
            if (nullFd >= 0) {
                ::dup2(nullFd, STDOUT_FILENO);
                ::close(nullFd);
            }
            for (int fd : {inPipe[0], inPipe[1], errPipe[0], errPipe[1]}) ::close(fd);

            std::string prog = executable.string();
            std::vector<std::string> copy = args;
            std::vector<char*> argv;
            argv.reserve(copy.size() + 2);
            argv.push_back(prog.data());
            for (auto& arg : copy) argv.push_back(arg.data());
            argv.push_back(nullptr);
            ::execvp(prog.c_str(), argv.data());
            ::_exit(127);
        }

        ::close(inPipe[0]);
        ::close(errPipe[1]);
        pid_ = child;
        stdinFd_ = inPipe[1];
        stderrFd_ = errPipe[0];
        stderrReader_ = std::thread([this] { readStderrLoop(); });
    }

    ~PipeProcess() {
        try {
            (void)finish(std::chrono::seconds(5));
        } catch (...) {}
    }

    PipeProcess(const PipeProcess&) = delete;
    PipeProcess& operator=(const PipeProcess&) = delete;

    bool writeAll(const uint8_t* data, size_t size) {
        if (stdinFd_ < 0) return false;
        size_t offset = 0;
        while (offset < size) {
            const ssize_t written = ::write(stdinFd_, data + offset, size - offset);
            if (written > 0) {
                offset += static_cast<size_t>(written);
                continue;
            }
            if (written < 0 && errno == EINTR) continue;
            return false;
        }
        return true;
    }

    void closeStdin() {
        if (stdinFd_ >= 0) {
            ::close(stdinFd_);
            stdinFd_ = -1;
        }
    }

    int finish(std::chrono::milliseconds timeout = std::chrono::seconds(30)) {
        closeStdin();
        if (!finished_) {
            finished_ = true;
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            int status = 0;
            bool reaped = false;
            while (std::chrono::steady_clock::now() < deadline) {
                const pid_t res = ::waitpid(pid_, &status, WNOHANG);
                if (res == pid_) {
                    reaped = true;
                    break;
                }
                if (res < 0 && errno != EINTR) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (!reaped) {
                ::kill(pid_, SIGTERM);
                const auto termDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (std::chrono::steady_clock::now() < termDeadline) {
                    const pid_t res = ::waitpid(pid_, &status, WNOHANG);
                    if (res == pid_) {
                        reaped = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!reaped) {
                    ::kill(pid_, SIGKILL);
                    while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
                }
                exitCode_ = -1;
            } else if (WIFEXITED(status)) {
                exitCode_ = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exitCode_ = 128 + WTERMSIG(status);
            } else {
                exitCode_ = -1;
            }
        }
        if (stderrReader_.joinable()) stderrReader_.join();
        return exitCode_;
    }

    std::string stderrOutput() const {
        std::lock_guard lock(stderrMutex_);
        return stderrText_;
    }

private:
    static constexpr size_t MaxStderrBytes = 8192;

    void readStderrLoop() {
        char buf[1024];
        while (true) {
            const ssize_t n = ::read(stderrFd_, buf, sizeof(buf));
            if (n > 0) {
                std::lock_guard lock(stderrMutex_);
                stderrText_.append(buf, static_cast<size_t>(n));
                if (stderrText_.size() > MaxStderrBytes) stderrText_.erase(0, stderrText_.size() - MaxStderrBytes);
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        if (stderrFd_ >= 0) {
            ::close(stderrFd_);
            stderrFd_ = -1;
        }
    }

    pid_t pid_ = -1;
    int stdinFd_ = -1;
    int stderrFd_ = -1;
    bool finished_ = false;
    int exitCode_ = -1;
    mutable std::mutex stderrMutex_;
    std::string stderrText_;
    std::thread stderrReader_;
};

}
