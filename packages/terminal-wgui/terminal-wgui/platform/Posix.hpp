#pragma once

// Linux and macOS: non-blocking PTY via openpty/fork/execvp with TIOCSWINSZ resize and SIGHUP/SIGKILL teardown.

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <lattice-tools/Exception.hpp>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <util.h>
#else
#include <pty.h>
#endif

extern char** environ;

namespace TerminalWgui::Platform {

class Pty;
using Error = Lattice::Exception<Pty>;
constexpr size_t MaxReadPerTick = 64 * 1024;

inline std::string defaultShell() {
    if (const char* env = std::getenv("SHELL"); env && *env && ::access(env, X_OK) == 0) return env;
    return "/bin/sh";
}

inline std::filesystem::path applicationDirectory() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> filename(size);
    if (_NSGetExecutablePath(filename.data(), &size) == 0)
        return std::filesystem::canonical(filename.data()).parent_path();
    return {};
#else
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : exe.parent_path();
#endif
}

inline std::vector<std::string> buildChildEnvironment(const std::filesystem::path& appDir) {
    std::vector<std::string> env;
    const std::string entry = appDir.empty() ? std::string{} : appDir.string();
    bool sawPath = false;
    for (char** p = ::environ; p && *p; ++p) {
        std::string_view item(*p);
        if (item.starts_with("TERM=") || item.starts_with("COLORTERM=")) continue;
        if (!entry.empty() && item.starts_with("PATH=")) {
            sawPath = true;
            const std::string_view value = item.substr(5);
            bool already = false;
            size_t pos = 0;
            while (pos <= value.size()) {
                const size_t next = value.find(':', pos);
                const auto segment =
                    value.substr(pos, next == std::string_view::npos ? value.size() - pos : next - pos);
                if (segment == entry) {
                    already = true;
                    break;
                }
                if (next == std::string_view::npos) break;
                pos = next + 1;
            }
            env.push_back(already ? std::string(item) : ("PATH=" + entry + ":" + std::string(value)));
            continue;
        }
        env.emplace_back(item);
    }
    if (!sawPath && !entry.empty()) env.push_back("PATH=" + entry);
    env.emplace_back("TERM=xterm-256color");
    env.emplace_back("COLORTERM=truecolor");
    return env;
}

class Pty final {
public:
    Pty() = default;
    ~Pty() { close(); }

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;

    void start(const std::string& shell, const std::string& command, const std::vector<std::string>& args,
               const std::string& cwd, uint32_t cols, uint32_t rows) {
        close();
        const std::string program = !command.empty() ? command : (shell.empty() ? defaultShell() : shell);

        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(std::clamp<uint32_t>(cols, 1, 1024));
        ws.ws_row = static_cast<unsigned short>(std::clamp<uint32_t>(rows, 1, 512));

        int master = -1;
        int slave = -1;
        if (::openpty(&master, &slave, nullptr, nullptr, &ws) != 0) throw Error("Failed to open PTY: errno {}", errno);

        const auto setFlags = [](int fd) {
            const int flags = ::fcntl(fd, F_GETFD, 0);
            if (flags >= 0) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
        };
        setFlags(master);
        setFlags(slave);

        const int statusFlags = ::fcntl(master, F_GETFL, 0);
        if (statusFlags >= 0) ::fcntl(master, F_SETFL, statusFlags | O_NONBLOCK);

        // Prepare argv and envp before fork() so the child performs only async-signal-safe calls.
        auto envStorage = buildChildEnvironment(applicationDirectory());
        std::vector<char*> envp;
        envp.reserve(envStorage.size() + 1);
        for (auto& item : envStorage) envp.push_back(item.data());
        envp.push_back(nullptr);

        std::vector<char*> argv;
        argv.reserve(args.size() + 2);
        argv.push_back(const_cast<char*>(program.c_str()));
        for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);

        const char* cwdPath = cwd.empty() ? nullptr : cwd.c_str();
        const pid_t pid = ::fork();
        if (pid < 0) {
            const int err = errno;
            ::close(master);
            ::close(slave);
            throw Error("Failed to fork PTY child: errno {}", err);
        }

        if (pid == 0) {
            ::close(master);
            ::setsid();
            ::ioctl(slave, TIOCSCTTY, 0);
            ::dup2(slave, STDIN_FILENO);
            ::dup2(slave, STDOUT_FILENO);
            ::dup2(slave, STDERR_FILENO);
            if (slave > STDERR_FILENO) ::close(slave);

            sigset_t empty;
            ::sigemptyset(&empty);
            ::sigprocmask(SIG_SETMASK, &empty, nullptr);
            for (int sig : {SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU})
                ::signal(sig, SIG_DFL);

            if (cwdPath && ::chdir(cwdPath) != 0) ::_exit(126);

            ::environ = envp.data();
            ::execvp(program.c_str(), argv.data());
            ::_exit(127);
        }

        ::close(slave);
        master_ = master;
        pid_ = pid;
        exited_ = false;
        exitCode_ = 0;
        pendingWrite_.clear();
        cols_ = ws.ws_col;
        rows_ = ws.ws_row;
    }

    void write(std::string_view data) {
        if (master_ < 0 || data.empty()) return;
        pendingWrite_.append(data);
        flushWrite();
    }

    void resize(uint32_t cols, uint32_t rows) {
        const uint32_t clampedCols = std::clamp<uint32_t>(cols, 1, 1024);
        const uint32_t clampedRows = std::clamp<uint32_t>(rows, 1, 512);
        if (clampedCols == cols_ && clampedRows == rows_) return;
        cols_ = clampedCols;
        rows_ = clampedRows;
        if (master_ < 0) return;
        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(cols_);
        ws.ws_row = static_cast<unsigned short>(rows_);
        ::ioctl(master_, TIOCSWINSZ, &ws);
    }

    std::string read() {
        flushWrite();
        std::string output;
        if (master_ < 0) return output;

        std::array<char, 16384> buffer{};
        while (output.size() < MaxReadPerTick) {
            const size_t want = std::min(buffer.size(), MaxReadPerTick - output.size());
            const ssize_t n = ::read(master_, buffer.data(), want);
            if (n > 0) {
                output.append(buffer.data(), static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            ::close(master_);
            master_ = -1;
            break;
        }
        reap();
        return output;
    }

    bool running() {
        reap();
        return pid_ > 0 && !exited_;
    }

    int exitCode() const noexcept { return exitCode_; }

    void close() {
        pendingWrite_.clear();
        if (master_ >= 0) {
            ::close(master_);
            master_ = -1;
        }
        if (pid_ > 0 && !exited_) {
            ::kill(-pid_, SIGHUP);
            if (!reap()) {
                ::kill(-pid_, SIGKILL);
                reap();
            }
        }
        pid_ = -1;
    }

private:
    void flushWrite() {
        if (master_ < 0 || pendingWrite_.empty()) return;
        size_t offset = 0;
        while (offset < pendingWrite_.size()) {
            const ssize_t n = ::write(master_, pendingWrite_.data() + offset, pendingWrite_.size() - offset);
            if (n > 0) {
                offset += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        if (offset > 0) pendingWrite_.erase(0, offset);
    }

    void recordStatus(int status) {
        exited_ = true;
        exitCode_ = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
    }

    bool reap() {
        if (pid_ <= 0 || exited_) return exited_;
        int status = 0;
        const pid_t result = ::waitpid(pid_, &status, WNOHANG);
        if (result == pid_) {
            recordStatus(status);
            return true;
        }
        if (result < 0 && errno == ECHILD) {
            exited_ = true;
            return true;
        }
        return false;
    }

    int master_ = -1;
    pid_t pid_ = -1;
    bool exited_ = false;
    int exitCode_ = 0;
    uint32_t cols_ = 80;
    uint32_t rows_ = 24;
    std::string pendingWrite_;
};

}
