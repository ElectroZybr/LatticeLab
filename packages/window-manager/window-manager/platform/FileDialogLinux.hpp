#pragma once
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <lattice-tools/Exception.hpp>
#include "../WindowAPI.hpp"

struct GLFWwindow;

namespace WindowManager::Platform {

inline std::optional<std::filesystem::path> findDialogBinary(std::string_view name) {
    const char* env = std::getenv("PATH");
    for (std::string_view p = env ? env : ""; !p.empty();) {
        const size_t sep = p.find(':');
        const auto dir = p.substr(0, sep);
        if (auto c = std::filesystem::path(dir) / name; !dir.empty() && ::access(c.c_str(), X_OK) == 0) return c;
        p = sep == std::string_view::npos ? std::string_view{} : p.substr(sep + 1);
    }
    return std::nullopt;
}

inline bool runDialogProcess(const std::filesystem::path& exe, std::vector<std::string> args, std::string& out) {
    int pfd[2]{-1, -1};
    if (::pipe(pfd) != 0) throw Lattice::Exception<WindowAPI>("FileDialog: pipe failed");
    for (int fd : pfd) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : pfd) ::close(fd);
        throw Lattice::Exception<WindowAPI>("FileDialog: fork failed");
    }
    if (pid == 0) {
        ::dup2(pfd[1], STDOUT_FILENO);
        for (int fd : pfd) ::close(fd);
        std::string prog = exe.string();
        std::vector<char*> argv{prog.data()};
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(prog.c_str(), argv.data());
        ::_exit(127);
    }
    ::close(pfd[1]);
    char buf[1024];
    for (ssize_t n = 0; (n = ::read(pfd[0], buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR);)
        if (n > 0) out.append(buf, size_t(n));
    ::close(pfd[0]);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

inline std::optional<std::filesystem::path> showFileDialog(GLFWwindow*, const FileDialogOptions& opt, bool save) {
    std::vector<std::string> args;
    auto exe = findDialogBinary("zenity");
    if (exe) {
        args.push_back("--file-selection");
        if (save) args.insert(args.end(), {"--save", "--confirm-overwrite"});
        if (!opt.title.empty()) args.push_back("--title=" + opt.title);
        if (!opt.defaultPath.empty()) args.push_back("--filename=" + opt.defaultPath.string());
        for (const auto& f : opt.filters) args.push_back("--file-filter=" + f);
    } else if ((exe = findDialogBinary("kdialog"))) {
        args = {save ? "--getsavefilename" : "--getopenfilename",
                opt.defaultPath.empty() ? "." : opt.defaultPath.string()};
        if (!opt.filters.empty()) {
            std::string j;
            for (const auto& f : opt.filters) j += (j.empty() ? "" : " ") + f;
            args.push_back(std::move(j));
        }
        if (!opt.title.empty()) args.insert(args.end(), {"--title", opt.title});
    } else
        throw Lattice::Exception<WindowAPI>("FileDialog: neither zenity nor kdialog found in PATH");
    std::string out;
    if (!runDialogProcess(*exe, std::move(args), out)) return std::nullopt;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out.empty() ? std::nullopt : std::optional{std::filesystem::path(out)};
}

} // namespace WindowManager::Platform
