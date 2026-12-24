#pragma once

#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <vector>

namespace Wgui {

/// Discovers, layers, and watches icon image files across package, project, and user config folders.
class IconCatalog final {
public:
    struct Root { std::filesystem::path folder; };

    explicit IconCatalog(std::vector<std::filesystem::path> roots = {});

    uint64_t revision() const noexcept { return revision_; }
    const std::filesystem::path& appRoot() const noexcept { return appRoot_; }
    bool poll();
    void reload();
    nlohmann::json payload() const;

private:
    struct FileEntry {
        std::filesystem::path file;
        std::filesystem::path rootFolder;
        size_t rootIndex = 0;
        size_t depth = 0;
        uintmax_t size = 0;
        int64_t mtime = 0;

        bool operator==(const FileEntry&) const = default;
    };

    std::vector<Root> activeRoots() const;
    std::vector<FileEntry> scan() const;
    void loadFiles(const std::vector<FileEntry>& entries);

    std::vector<Root> explicitRoots_;
    std::filesystem::path appRoot_;
    uint64_t revision_ = 0;
    bool loaded_ = false;
    std::vector<FileEntry> lastFiles_;
    nlohmann::json icons_ = nlohmann::json::object();
};

}
