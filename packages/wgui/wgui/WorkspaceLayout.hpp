#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <wgui/GroupBounds.hpp>
#include <wgui/Instances.hpp>
#include <wgui/platform/Placement.hpp>

namespace Lattice {
class Document;
class DocumentIO;
} // namespace Lattice

namespace Wgui {

class BarCatalog;
class Protocol;

// Manages the explicit Window -> Group -> Panel tree, layout variants, group-side links, folds, and snapping.
// Holds no transport, WebSocket stream, Electron handle, or catalog-asset state. Host thread only.
class WorkspaceLayout final {
public:
    WorkspaceLayout(Lattice::NodeSystem& nodes, Instances& instances, Protocol& protocol, int64_t& snapPx,
                    std::function<nlohmann::json()> catalogViews, std::function<BarCatalog*()> bars);

    void onParamChanged(Lattice::ExportId id, Lattice::ParamChange change);

    bool isGroupSide(Lattice::ExportId id) const;
    bool respectsLayout(Lattice::ExportId from, Lattice::ExportId to) const;
    void decorateNode(Lattice::NodeId id, nlohmann::json& description) const;
    bool trySet(Lattice::ExportId id, const nlohmann::json& value, const nlohmann::json& request);

    std::optional<Instances> findPanel(const std::string& name) const;
    std::optional<Instances> findGroup(const std::string& name) const;

    nlohmann::json windowStates(const nlohmann::json& panelViews);
    nlohmann::json panelTree(nlohmann::json& groups, const nlohmann::json* panelViews = nullptr) const;

    Lattice::ParamResult loadLayout(Lattice::DocumentIO& io, const std::filesystem::path& file);
    Lattice::Document captureLayout() const;
    int64_t layoutChanges() const noexcept { return layoutChanges_; }
    const nlohmann::json& layout() const noexcept { return layout_; }
    uint64_t layoutEdits() const noexcept { return layoutEdits_; }
    uint64_t layoutStructureEdit() const noexcept { return layoutStructureEdit_; }

    std::optional<Platform::WindowBox> windowBox(const std::string& name) const;
    void recordWindow(const std::string& name, const nlohmann::json& observed, std::optional<uint64_t> applied = {});
    void reportWindowState(const std::string& name, const nlohmann::json& state,
                           std::optional<uint64_t> revision = std::nullopt,
                           const std::optional<std::array<double, 2>>& groupMinimum = std::nullopt);
    void newWindow();
    void removeWindow(const std::string& name);
    void windowCommand(const std::string& name, std::string_view command);
    void addPanel(const std::string& name, const std::string& kind, const std::string& groupName,
                  const std::string& windowName);
    std::optional<Lattice::NodeId> removePanel(const std::string& name, std::optional<uint64_t> generation = {});
    void arrange(const nlohmann::json& request);
    nlohmann::json foldGesture(const nlohmann::json& request);
    bool toggleFold(const std::string& groupName, const std::string& side, uint64_t layoutEdits,
                    uint64_t layoutRevision);
    bool snapBoundary(Lattice::ExportId id, Lattice::ExportId expectedSource, double value,
                      const std::string& coalesce = {});
    std::string activatePanel(const std::string& kind, const std::string& preferredGroup, const std::string& window,
                              bool newInstance);
    void closePanel(const std::string& name, int64_t generation);

private:
    struct GeometryRequest {
        uint64_t generation = 0;
        uint64_t revision = 0;
        nlohmann::json values = nlohmann::json::object();
    };

    struct GroupMinimum {
        uint64_t generation;
        std::array<double, 2> size;
    };

    struct FoldMetrics {
        uint64_t generation;
        std::array<double, 2> extent;
        std::unordered_map<std::string, std::array<double, 2>> strips;
    };

    struct GroupGeometry {
        Lattice::NodeId owner = Lattice::InvalidNodeId;
        GroupBounds bounds{};
        std::array<Lattice::ExportId, 4> sides{};
        bool occupied = false;
    };

    struct FoldChange {
        Lattice::NodeId owner;
        int side;
        double threshold;
        double strip;
        double extent;
        double minimum;
        bool opening;
    };

    struct FoldPlan {
        std::vector<FoldChange> changes;
        double threshold;
        double strip;
        bool opening;
        std::array<double, 2> range;
    };

    Lattice::NodeSystem& nodes_;
    Instances& instances_;
    Protocol& protocol_;
    int64_t& snapPx_;
    std::function<nlohmann::json()> catalogViews_;
    std::function<BarCatalog*()> bars_;

    nlohmann::json layout_ = nullptr;
    uint64_t layoutRevision_ = 0;
    int64_t layoutChanges_ = 0;
    bool recordingLayout_ = false;
    uint64_t layoutEdits_ = 0;
    uint64_t layoutStructureEdit_ = 0;
    uint64_t nextWindow_ = 1;
    std::unordered_map<Lattice::NodeId, GeometryRequest> geometryRequests_;
    std::unordered_map<Lattice::NodeId, GroupMinimum> groupMinimum_;
    std::unordered_map<Lattice::NodeId, FoldMetrics> foldMetrics_;
    uint64_t geometryRevision_ = 0;
    bool observingWindow_ = false;

    static bool isBoundsParameter(std::string_view name);
    static bool isWindowGeometry(std::string_view name);
    static std::optional<double> gestureStart(const nlohmann::json& request);
    static bool inSideRange(double value, std::array<double, 2> range);
    static bool foldedAlong(const nlohmann::json& state, int axis);
    [[noreturn]] static void rejectSideRange();

    std::vector<Lattice::NodeId> children(Lattice::NodeId owner, Lattice::BlueprintId type) const;
    Instances ensure(const Instances& owner, std::string_view type, const std::string& name) const;
    nlohmann::json readJsonParam(Lattice::ExportId id) const;
    nlohmann::json foldedState(Lattice::NodeId group) const;

    void layoutParameterChanged(Lattice::ExportId id);
    void windowParameterChanged(Lattice::ExportId id);

    std::string sideAddress(Lattice::ExportId id) const;
    bool sameSideAxis(Lattice::ExportId first, Lattice::ExportId second) const;
    void linkSide(Lattice::ExportId from, Lattice::ExportId to);
    bool followsSide(Lattice::ExportId side, Lattice::ExportId source) const;
    std::vector<GroupGeometry> windowGroups(Lattice::ExportId source,
                                            const std::unordered_set<std::string>* moved = nullptr) const;
    double openMinimum(Lattice::NodeId window, int axis) const;
    std::array<double, 2> sideRange(Lattice::ExportId source, std::span<const GroupGeometry> groups,
                                    std::span<const FoldChange> changes, bool includeOwnRules = true) const;
    std::array<double, 2> sideRange(Lattice::ExportId source, bool includeOwnRules = true) const;
    Lattice::ExportId sideRoot(Lattice::ExportId side) const;
    void describeGroupSide(nlohmann::json& entry, Lattice::ExportId id) const;
    bool hasIncompatibleFollower(Lattice::ExportId source) const;

    std::optional<FoldChange> foldCandidate(const GroupGeometry& group, int side, bool opening) const;
    std::optional<FoldPlan> boundaryFold(Lattice::ExportId source, bool increasing,
                                         std::span<const GroupGeometry> groups,
                                         std::optional<Lattice::NodeId> preferred = std::nullopt) const;
    std::optional<FoldPlan> boundaryFold(Lattice::ExportId source, bool increasing) const;
    std::array<double, 2> resizeRange(Lattice::ExportId source) const;
    nlohmann::json describeFold(const FoldChange& change, std::optional<double> gestureStart = std::nullopt) const;
    nlohmann::json describeFoldPlan(const FoldPlan& plan) const;
    void applyFold(Lattice::ExportId source, const FoldPlan& plan, double position,
                   std::optional<double> gestureStart = std::nullopt);
    bool resizeFold(Lattice::ExportId source, double value, std::optional<double> gestureStart = std::nullopt);
    void recordFoldMetrics(const nlohmann::json& metrics);
    bool toggleFold(Lattice::NodeId group, std::string_view side);

    void rebindSide(Lattice::ExportId id, std::string_view path);
    bool joinContact(Lattice::ExportId source, const GroupGeometry& group, int side,
                     const std::vector<GroupGeometry>& groups);
    bool joinBoundaryContacts(Lattice::ExportId source);
    void setGroupSide(Lattice::ExportId id, const nlohmann::json& value, std::optional<double> start,
                      const std::string& coalesce = {}, bool viaLink = false);

    void removeEmptyWindow(Lattice::NodeId window);
    void arrangeTree(const nlohmann::json& layoutSpec);
};

} // namespace Wgui
