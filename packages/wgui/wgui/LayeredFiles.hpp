#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace Wgui::Layered {

struct Root {
    std::filesystem::path folder;
    std::string package;
};

struct ScannedFile {
    std::filesystem::path file;
    std::filesystem::path rootFolder;
    std::string package;
    size_t rootIndex = 0;
    size_t depth = 0;
    uintmax_t size = 0;
    int64_t mtime = 0;

    bool operator==(const ScannedFile&) const = default;
};

inline std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return value;
}

inline size_t pathDepth(const std::filesystem::path& relative) {
    size_t depth = 0;
    for (const auto& _ : relative) ++depth;
    return depth > 0 ? depth - 1 : 0;
}

/// Collects layered roots in precedence order: `packages/*/config/<subpath>` → `config/<subpath>` →
/// `user/config/<subpath>`.
inline std::vector<Root> collectRoots(const std::filesystem::path& appRoot, const std::filesystem::path& subpath) {
    std::vector<Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (const auto dir = appRoot / "packages"; std::filesystem::is_directory(dir, error)) {
        for (std::filesystem::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
            if (!it->is_directory(error) || error) {
                error.clear();
                continue;
            }
            if (std::filesystem::is_directory(it->path() / "config" / subpath, error)) packages.push_back(it->path());
        }
    }
    std::ranges::sort(packages);
    for (const auto& pkg : packages) roots.push_back({pkg / "config" / subpath, lowercase(pkg.filename().string())});
    roots.push_back({appRoot / "config" / subpath, {}});
    roots.push_back({appRoot / "user" / "config" / subpath, {}});
    return roots;
}

/// Scans all `roots` recursively with safe error handling, filtering files by `accept`.
inline std::vector<ScannedFile> scan(const std::vector<Root>& roots,
                                     const std::function<bool(const std::filesystem::path&)>& accept) {
    std::vector<ScannedFile> entries;
    const auto options = std::filesystem::directory_options::follow_directory_symlink |
                         std::filesystem::directory_options::skip_permission_denied;
    for (size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const auto& root = roots[rootIndex];
        std::error_code error;
        if (!std::filesystem::is_directory(root.folder, error)) continue;
        for (std::filesystem::recursive_directory_iterator it(root.folder, options, error), end; !error && it != end;
             it.increment(error)) {
            const auto& item = *it;
            if (!item.is_regular_file(error) || error) {
                error.clear();
                continue;
            }
            const auto& file = item.path();
            if (!accept(file)) continue;
            const auto depth = pathDepth(file.lexically_relative(root.folder));
            const auto size = item.file_size(error);
            const auto mtime = static_cast<int64_t>(item.last_write_time(error).time_since_epoch().count());
            entries.push_back({file, root.folder, root.package, rootIndex, depth, size, mtime});
        }
    }
    std::ranges::sort(entries, [](const ScannedFile& left, const ScannedFile& right) {
        return std::tie(left.rootIndex, left.depth, left.file) < std::tie(right.rootIndex, right.depth, right.file);
    });
    return entries;
}

} // namespace Wgui::Layered
