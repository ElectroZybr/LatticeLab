#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/Mutations.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/PackagesView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/TableAPI.hpp>
#include "Variants.hpp"

namespace Lattice {
class FileSet;
class FileVariants;
}

namespace Serialization {

struct Runtime {
    Lattice::TreeView tree;
    Lattice::ExportsView exports;
    Lattice::TreeControl control;
    Lattice::MutationsView mutations;
    Lattice::PackagesView packages;
};

/**
 * Applies configuration layers to the runtime tree and stores explicitly assigned values.
 *
 * Two layers over the defaults of composition: the project (configuration files of the packages' own `config/`
 * folders, of `config/` and of `user/config/`, read only) and the user (`user/runtime.yaml`, explicit writes,
 * saved). A section defined by several files has variants (Variants): a param of the node it addresses, named after
 * the section (`[Theme]` — `theme`), chooses one, and a new choice writes its values over the package's default in
 * place, the user's over them. Keys: `name` — a child or a param, `Type` — every child of that type, `Type.name` — one
 * instance, built when missing; a slot takes `slot = "Implementation"` or
 * `slot.Implementation.param`; a table (a node with Lattice::Table) takes a file, a list of
 * files or the data itself, `{columns, rows}`. Both layers apply again to every node built later, so a
 * branch from the CLI or a replaced implementation gets the same values.
 *
 * File parsing/writing belongs to the supplied StdIo subsystem.
 */
class Serializer {
public:
    Serializer(Runtime rt, Lattice::NodeId root, Lattice::DocumentIO& io, std::filesystem::path project = "config");
    ~Serializer();
    Serializer(const Serializer&) = delete;
    Serializer& operator=(const Serializer&) = delete;
    /// Boot runtime world: load enabled packages, build startup branches, then apply project + user profile.
    void boot(std::optional<std::string> profile = std::nullopt);
    std::string profile() const { return path_.empty() ? std::string("user/runtime.yaml") : path_.string(); }
    /// Without a path: the project layer (once) and the user layer; with one: that user file.
    void load(std::optional<std::string> path);
    void save(std::optional<std::string> path);
    std::string status() const;
    /// Grows with every change of the user layer; loading a file is not a change.
    uint64_t revision() const noexcept { return revision_ + rt_.tree.moveRevision(); }
    /// What loading skipped: values that were refused, keys that name nothing.
    const std::vector<std::string>& warnings() const { return warnings_; }

    /// Configured values of modified params in `params`, configured ranges in `ranges`, each by export id.
    /// `tables` maps each modified table export id to `row -> column -> configuredValue`;
    /// `sections` maps the node of a section with variants to its `{path, count}` of modified params;
    /// `modified` maps each node with modified descendants to its total count;
    /// `targets` maps each node with variant/resource save targets to an array of `{section, name, resource, count,
    /// defaultPath, extensions}`.
    Lattice::Object overrides() const;
    /// Restore the configured value, keeping the active range.
    void revert(int64_t id);
    /// Restore the configured range, keeping the current value or link.
    void revertRange(int64_t id);
    /// Restore the configured values of every modified cell in `row` of table export `table`.
    void revertRow(int64_t table, int64_t row);
    /// The user's values of a section and its chosen variant as a new variant in `user/config/`, chosen: the values
    /// are the configuration's now, no longer the user's. The same name again rewrites that variant.
    void saveVariant(std::string path, std::string name);
    /// Save any node subtree (or the whole Root under `[Lattice]`, or an editable FileVariants section) to `path`.
    /// When written inside `user/config/`, re-indexes variants, selects the saved variant if applicable, and updates
    /// baselines.
    void saveConfig(int64_t node, std::string path, std::optional<std::string> section = std::nullopt);
    /// Grows with every change of the user's values or of what the configuration gives them.
    uint64_t changes() const noexcept { return revision() + baselines_; }

private:
    struct Layer {
        Lattice::Object tree;
        /// Dotted key path → "file:line:column" (or the file when positions are unknown).
        std::unordered_map<std::string, std::string> origins;
        bool project = false;
    };

    /// What counts as new: nodes and params built after the last application.
    struct Since {
        uint64_t generation = 0;
        Lattice::ExportId exports = 0;
    };

    Runtime rt_;
    Lattice::NodeId root_;
    uint64_t generation_;
    Lattice::DocumentIO& io_;
    std::filesystem::path projectDirectory_;
    std::filesystem::path packagesDirectory_ = "packages"; // each package's `config/` holds its defaults
    std::filesystem::path userConfigDirectory_ = "user/config";
    Variants variants_;
    /// A choice param of a section with variants: its path and the node it addresses (the param is on that node, or
    /// on its parent for a child's section: `Theme/palette` chooses for `[Theme.palette]`).
    struct Choice {
        std::string path;
        Lattice::NodeId node = Lattice::InvalidNodeId;
        uint64_t generation = 0;
        Lattice::NodeId receiver = Lattice::InvalidNodeId;
        uint64_t receiverGeneration = 0;
    };
    std::unordered_map<Lattice::ExportId, Choice> choices_;
    std::filesystem::path path_;
    std::optional<Lattice::Document> document_;

    Layer project_, user_;
    std::unordered_map<Lattice::NodeId, uint64_t> startupBranches_;
    Lattice::Object inactivePackages_;
    bool loaded_ = false;
    uint64_t revision_ = 0;
    bool applyingProject_ = false;
    bool applying_ = false; // builds made while applying are visited by that application
    Since seen_;

    uint64_t observer_;
    uint64_t mutationObserver_ = 0;
    uint64_t builds_;
    std::unordered_map<Lattice::ExportId, Lattice::Value> overrides_;
    struct CellOverride {
        Lattice::Value baseline;
        Lattice::Value current;
    };
    struct RowOverride {
        std::string configuredKey;
        bool hasKey = false;
        std::unordered_map<std::string, CellOverride> cells;
    };
    struct TableOverride {
        Lattice::NodeId owner = Lattice::InvalidNodeId;
        uint64_t generation = 0;
        std::unordered_map<int64_t, RowOverride> rows;
        Lattice::Object unapplied;
        std::optional<Lattice::Object> deferredPatch;
        std::string deferredKeys;
        std::string deferredWhere;

        bool empty() const noexcept { return rows.empty() && unapplied.empty() && !deferredPatch; }
    };
    std::unordered_map<Lattice::ExportId, TableOverride> tableOverrides_;
    struct Baseline {
        Lattice::Value setting;
        std::optional<Lattice::ParamRange> bounds;
    };
    std::unordered_map<Lattice::ExportId, Baseline> baseline_;
    uint64_t baselines_ = 0; // changes of baseline_ after loading
    std::unordered_map<Lattice::NodeId, uint64_t> declarations_;
    struct ProjectInstance {
        uint64_t generation;
        std::string path;
        std::string type;
    };
    // Only instances built by the project layer. The registry still owns the tree.
    std::unordered_map<Lattice::NodeId, ProjectInstance> projectInstances_;
    /// What the user layer wrote to a table — a path, not the rows read from it — by table export id.
    std::unordered_map<Lattice::ExportId, std::pair<uint64_t, Lattice::Value>> tables_;
    std::vector<std::string> warnings_;
    // A choice that names a node this application has only just added: the node is built
    // later, and the choice is tried again then (built()).
    struct Waiting {
        Lattice::ExportId id;
        Lattice::Value value;
        std::string path, where;
    };
    std::vector<Waiting> waiting_;
    bool added_ = false; // this application added nodes, built after it
    bool deferChoice_ = false, choiceDeferred_ = false;
    std::unordered_set<std::string> warned_;

    void changed(Lattice::ExportId id, Lattice::ParamChange change);
    void onMutation(const Lattice::MutationEvent& event);
    std::vector<std::string> tableColumnNames(Lattice::ExportId tableId) const;
    std::optional<Lattice::Value> tableReadCell(Lattice::ExportId tableId, int64_t row, size_t colIndex) const;
    std::optional<std::vector<std::string>> tableRowKeys(Lattice::ExportId tableId) const;
    void tableSetCell(Lattice::ExportId tableId, int64_t row, const std::string& column, const Lattice::Value& value);
    Lattice::Object tableLayer(Lattice::ExportId tableId) const;
    bool hasPendingFileVariant(Lattice::NodeId node) const;
    void applyTablePatch(Lattice::ExportId tableId, const Lattice::Object& patch, const std::string& keys,
                         const std::string& loc, bool project);
    void applyDeferredTablePatches(Lattice::NodeId under = Lattice::InvalidNodeId);
    bool clearTableOverridesUnder(Lattice::NodeId owner);
    /// What the user layer keeps of a param: its value, or `&name` while it follows another export.
    Lattice::Value saved(Lattice::ExportId id) const;
    void restoreProjectRanges(const std::unordered_set<Lattice::NodeId>& owners);
    /// A write as the layers give it: `&name` links (ExportsView::set).
    Lattice::ParamResult write(Lattice::ExportId id, const Lattice::Value& value);
    Lattice::ParamResult writeConfigured(Lattice::ExportId id, const Lattice::Value& value);
    Baseline captureBaseline(Lattice::ExportId id) const;
    void built();
    void loadProject();
    void indexVariants(std::vector<std::string>& warnings);
    Variants::FileSections fileSections();
    std::vector<Variants::Root> roots() const;
    /// Takes what the configuration gives the params from `since` (below `owners`, when given) as their baseline.
    void remember(Lattice::ExportId since, const std::unordered_set<Lattice::NodeId>* owners = nullptr);
    /// Nodes of a section with variants: the owners of its choice params.
    std::unordered_set<Lattice::NodeId> sectionNodes(const std::string& path) const;
    bool below(Lattice::ExportId id, const std::unordered_set<Lattice::NodeId>& owners) const;
    /// Every param of a node and its children, as a configuration writes them (variant choices left out unless
    /// requested).
    Lattice::Object snapshot(Lattice::NodeId owner, bool includeResourceChoices = false) const;
    std::vector<std::string> nodeKeys(Lattice::NodeId target) const;
    Lattice::Document captureResource(const std::string& path, bool requireToml) const;
    void reindexVariants();
    void applySavedVariant(const std::string& path, const std::string& name, bool resource,
                           const std::vector<Lattice::ExportId>& mine);
    void apply(const Layer& layer, Since since, bool deferFiles = false);
    /// The choice of a section with variants, named after the section's last key: on the node it addresses, or on its
    /// parent when that node is a child of a branch (as a slot's choice).
    void choice(Lattice::NodeId owner, const std::string& path);
    Lattice::ParamResult choose(const std::string& path, const std::string& name);
    Lattice::FileVariants* fileReceiver(const Choice& choice) const;
    void bindFileReceivers(const Variants::FileSections& files);
    void applyInitialFiles();
    void bindNewFileVariants(Since since);
    void applyVariant(const Lattice::Object& tree, const std::unordered_set<std::string>& projectTables,
                      std::vector<std::string>& kept);

    Lattice::Object layer(Lattice::NodeId owner);
    /// The key of a node in a saved layer: {type, name}; an empty type is a plain name.
    std::pair<std::string, std::string> key(Lattice::NodeId owner) const;
    std::string typeName(Lattice::BlueprintId type) const;
    bool declared(Lattice::NodeId owner) const;
    void checkRoot() const;
    static std::filesystem::path resolveProfilePath(const std::optional<std::string>& profile);
    void applyUserLayer(const std::filesystem::path& input, bool allowMissing);
    void buildPackageBranches(std::string_view onlyPackage);
    void warn(std::string text);
    void retry(const Waiting& waiting);
    void retryWaiting();

    struct Scope {
        const Layer& layer;
        Since since;
        std::unordered_map<Lattice::ExportId, Waiting>& links;
        // On a switch, defaults can configure retained instances but cannot declare new ones.
        const std::unordered_set<std::string>* projectTables = nullptr;
        std::vector<std::string>* keptVariantKeys = nullptr;
    };

    void visit(Lattice::NodeId owner, const Lattice::Object& config, const std::string& keys, const Scope& scope);
    void applyAliasEntry(Lattice::NodeId owner, const std::string& name, const Lattice::Value& spec,
                         const std::string& path, const Scope& scope);
    void applyAliases(Lattice::NodeId owner, const Lattice::Array& entries, const std::string& keys,
                      const Scope& scope);
    void param(Lattice::NodeId owner, Lattice::ExportId id, const std::string& name, const Lattice::Value& value,
               const std::string& keys, const Scope& scope);
    void instances(Lattice::NodeId owner, Lattice::BlueprintId type, std::string_view key,
                   const Lattice::Object& config, const std::string& keys, const Scope& scope,
                   std::span<const std::string> order = {});
    Lattice::NodeId addInstance(Lattice::NodeId owner, Lattice::BlueprintId type, std::string_view name, bool project);
    /// What builds an instance of `key`: the type when it composes, or the one implementation
    /// from the catalog of that name (`Light` → `Graphics::Light`).
    Lattice::BlueprintId buildable(Lattice::BlueprintId type, std::string_view key) const;
    bool branchOfPackage(Lattice::BlueprintId id) const; // composed by a package: started automatically or explicitly
    bool explicitPackage(Lattice::BlueprintId id) const;
    bool packageRoot(Lattice::BlueprintId id) const;
    bool startupBranch(Lattice::NodeId id) const;
    bool hasActiveRoot(Lattice::BlueprintId bp, std::string_view name) const;
    std::vector<std::string> projectExplicitNames(std::string_view pkgId) const;
    void assign(Lattice::ExportId id, const Lattice::Value& value, const std::string& keys, const Scope& scope);
    Lattice::NodeId named(Lattice::NodeId parent, std::string_view name) const;
    Lattice::BlueprintId type(std::string_view name) const;
    bool isType(Lattice::NodeId node, Lattice::BlueprintId type) const;
    /// A key of every instance of a type: its param, its child, or a type among its children.
    bool member(const std::vector<Lattice::NodeId>& instances, std::string_view key) const;
    bool fresh(Lattice::NodeId node, const Scope& scope) const;
    /// A table export takes rows: a file, a list of files (read by IO), `{columns, rows}`, or a row patch object.
    bool applyTableValue(Lattice::ExportId tableId, const Lattice::Value& value, const std::string& keys,
                         const Scope& scope);
    Lattice::Table* table(Lattice::ExportId tableId) const;
    bool tableAlive(Lattice::ExportId tableId, const TableOverride& entry) const;
    std::string where(const Scope& scope, const std::string& keys) const;
};
}
