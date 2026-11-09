#pragma once

// Linux and macOS: posix_spawn into its own process group, so Ctrl+C reaches only the runtime and the
// stop goes through Process::terminate; the standard streams are closed to keep the terminal for the CLI.

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <lattice-tools/Exception.hpp>
#include <optional>
#include <spawn.h>
#include <sstream>
#include <string>
#include <utility>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include <fcntl.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

extern char** environ;

namespace Wgui::Platform {

class Process;

inline std::filesystem::path applicationDirectory() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> filename(size);
    if (_NSGetExecutablePath(filename.data(), &size))
        throw Lattice::Exception<Process>("Could not locate the application");
    return std::filesystem::canonical(filename.data()).parent_path();
#else
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#endif
}

inline std::optional<std::filesystem::path> findExecutable(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path) return std::nullopt;
    std::stringstream directories(path);
    for (std::string directory; std::getline(directories, directory, ':');) {
        const auto candidate = std::filesystem::path(directory) / name;
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
    }
    return std::nullopt;
}

class Process final {
public:
    Process(const std::filesystem::path& program, const std::vector<std::string>& arguments,
            const std::vector<std::pair<std::string, std::string>>& environment) {
        std::vector<std::string> added;
        for (const auto& [key, value] : environment) added.push_back(key + "=" + value);
        std::vector<char*> envp;
        for (char** entry = environ; *entry; ++entry) envp.push_back(*entry);
        for (auto& entry : added) envp.push_back(entry.data());
        envp.push_back(nullptr);

        std::string name = program.string();
        std::vector<char*> argv{name.data()};
        std::vector<std::string> copies = arguments;
        for (auto& argument : copies) argv.push_back(argument.data());
        argv.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawnattr_t attributes;
        posix_spawn_file_actions_init(&actions);
        posix_spawnattr_init(&attributes);
        for (int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO})
            posix_spawn_file_actions_addopen(&actions, stream, "/dev/null", O_RDWR, 0);
        posix_spawnattr_setpgroup(&attributes, 0);
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
        const int error = posix_spawn(&pid_, name.c_str(), &actions, &attributes, argv.data(), envp.data());
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attributes);
        if (error) throw Lattice::Exception<Process>("Could not start {}: error {}", name, error);
    }

    ~Process() {
        if (!running()) return;
        ::kill(-pid_, SIGKILL);
        while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
    }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    int pid() const noexcept { return pid_; }

    bool running() {
        if (finished_) return false;
        int status = 0;
        if (::waitpid(pid_, &status, WNOHANG) == 0) return true;
        finished_ = true;
        exitCode_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        return false;
    }

    void terminate() noexcept {
        if (!finished_) ::kill(-pid_, SIGTERM);
    }

    int exitCode() const noexcept { return exitCode_; }

private:
    pid_t pid_ = -1;
    bool finished_ = false;
    int exitCode_ = 0;
};

}
