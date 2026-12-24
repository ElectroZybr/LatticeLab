#pragma once

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace Lattice {
class DocumentIO;
}

namespace Wgui {

/// Discovers, merges, and watches layered title/panel bar configurations across package, project, and user layers.
class BarCatalog final {
public:
    using LinkDescription = std::function<nlohmann::json(Lattice::ExportId)>;

    struct Root { std::filesystem::path folder; };

    explicit BarCatalog(Lattice::DocumentIO& io, std::vector<std::filesystem::path> roots = {});

    bool poll();
    void reload();
    const std::filesystem::path& appRoot() const noexcept { return appRoot_; }
    bool hasWindow(std::string_view name) const;

    nlohmann::json project(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, Lattice::NodeId wguiId,
                           std::string_view scope, std::string_view target, const nlohmann::json& panelViews,
                           const LinkDescription& describeLink = {}) const;

    nlohmann::json projectPanels(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                                 Lattice::NodeId wguiId, const nlohmann::json& panelViews,
                                 const LinkDescription& describeLink = {}) const;

    nlohmann::json projectContext(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                                  Lattice::NodeId wguiId, std::string_view target, const nlohmann::json& panelViews,
                                  const LinkDescription& describeLink = {}) const;

    nlohmann::json projectContexts(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                                   Lattice::NodeId wguiId, const nlohmann::json& panelViews,
                                   const LinkDescription& describeLink = {}) const;

    static Lattice::NodeId resolveNodePath(const Lattice::TreeView& tree, Lattice::NodeId from, std::string_view path);

private:
    struct FileEntry {
        std::filesystem::path file;
        size_t rootIndex = 0;
        size_t depth = 0;
        uintmax_t size = 0;
        int64_t mtime = 0;

        bool operator==(const FileEntry&) const = default;
    };

    using TargetEntries = std::map<std::string, nlohmann::json, std::less<>>;
    using ScopeTargets = std::map<std::string, TargetEntries, std::less<>>;
    using CatalogMap = std::map<std::string, ScopeTargets, std::less<>>;

    std::vector<Root> activeRoots() const;
    std::vector<FileEntry> scan() const;
    void loadFiles(const std::vector<FileEntry>& entries);

    Lattice::DocumentIO& io_;
    std::vector<Root> explicitRoots_;
    std::filesystem::path appRoot_;
    bool loaded_ = false;
    std::vector<FileEntry> lastFiles_;
    CatalogMap catalog_;
};

}
