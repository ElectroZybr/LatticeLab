#pragma once

#include <cstdint>
#include <filesystem>
#include <lattice-tools/Param.hpp>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace Lattice {
class DocumentIO;
}

namespace Wgui {

/// Discovers, merges, and watches view localization configs across package, project, and user layers.
class LocaleCatalog final {
public:
    struct Root {
        std::filesystem::path folder;
        std::string package; ///< Lowercase package name for package-local locales, empty for project/user layers.
    };

    explicit LocaleCatalog(Lattice::DocumentIO& io, std::string fallback = "en", std::vector<Root> roots = {});

    const std::string& current() const noexcept { return current_; }
    uint64_t revision() const noexcept { return revision_; }
    const std::filesystem::path& appRoot() const noexcept { return appRoot_; }
    std::vector<std::string> choices() const;

    Lattice::ParamResult select(std::string_view code);
    bool poll();
    void reload();

    nlohmann::json payload() const;

private:
    struct Entry {
        std::string locale;
        std::string prefix;
        std::filesystem::path file;
        size_t rootIndex = 0;
        size_t depth = 0;
        uintmax_t size = 0;
        int64_t mtime = 0;

        bool operator==(const Entry&) const = default;
    };

    struct Bundle {
        std::string name;
        std::string fallback;
        std::map<std::string, nlohmann::json> messages;
    };

    std::vector<Root> activeRoots() const;
    std::vector<Entry> scan() const;
    void syncCodes(const std::vector<Entry>& entries);
    void ensureLoaded() const;
    void loadEntries(const std::vector<Entry>& entries) const;

    Lattice::DocumentIO& io_;
    std::string fallback_;
    std::vector<Root> explicitRoots_;
    std::filesystem::path appRoot_;
    std::string current_;
    std::vector<std::string> codes_;
    uint64_t revision_ = 1;

    mutable bool loaded_ = false;
    mutable std::vector<Entry> lastEntries_;
    mutable std::map<std::string, Bundle> bundles_;
};

}
