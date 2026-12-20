#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <Lattice/kernel/ExportsView.hpp>
#include <glm/vec2.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ViewAPI.hpp>

#include "Group.hpp"
#include "GroupBounds.hpp"

namespace RguiDock {

/// C++ docking compositor implementing Rgui::ViewAPI: lays out Group children with Lattice &-linked
/// boundaries, supports pinwheels/T-junctions/corners/Tear/Through/snapping/collapse, and computes UnderlayRegion.
class Dock final : public Rgui::ViewAPI {
public:
    double snapPx = 8.0;
    bool opaquePanels = true;
    std::function<void(Panel&)> transfer;

    explicit Dock(Lattice::ExportsView exports = {}) : exports_(exports) {}
    ~Dock() override;

    Dock(const Dock&) = delete;
    Dock& operator=(const Dock&) = delete;

    std::string_view title() const override { return "LatticeLab"; }
    std::filesystem::path stylesheet() const override;

    void setGroups(std::vector<Group*> groups);
    Rgui::UnderlayRegion underlayRegion(glm::uvec2 fullSize) const noexcept;
    bool toggleCollapse(Group* group);

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;
    bool needsRedraw() const override;

private:
    struct Handle {
        Rml::Element* dividerEl = nullptr;
        Rml::Element* element = nullptr;
        int axis = 0;
        double pos = 0.0, start = 0.0, end = 1.0;
    };
    struct CornerHandle {
        Rml::Element* element = nullptr;
        double x = 0.0, y = 0.0;
    };
    struct MountedGroup {
        Group* group = nullptr;
        Rml::Element* rootEl = nullptr;
        Panel* mountedPanel = nullptr;
        Rgui::ViewAPI* mountedView = nullptr;
        std::array<double, 4> sides{};
        std::string tabs, edge;
        bool collapsed = false;
        std::vector<std::pair<Panel*, std::string>> panelLabels;
    };
    struct DragState {
        bool active = false;
        DragMode mode = DragMode::Line;
        std::vector<GroupBounds> baseBounds;
        std::vector<Splitter> grabs;
        std::array<double, 2> lastPos{};
        Rml::Element* handleEl = nullptr;
    };

    bool structureChanged() const;
    bool geometryChanged() const;
    void clearLayout();
    void rebuild();
    void mountGroup(Group* group);
    void buildHeader(Group* group, Rml::Element* groupEl, Panel* active);
    void addTab(Group* group, Rml::Element* headerEl, Panel* panel, bool isActive);
    void panelMenu(Rml::Element* tab, Panel& panel);
    void rebuildHandles();
    void addSplitterHandle(size_t idx, const Splitter& sp);
    void addCornerHandle(const Corner& c);
    void applyGeometry();
    std::vector<GroupBounds> buildBounds() const;
    void commitDrag(const DragResult& result);
    void linkSnappedEdges(const Splitter& grab, double snapped);
    void applyCollapseTransition(Group* group, bool collapse);
    void onGroupFocus(Group* group);
    void onTabClick(Group* group, const std::string& panelName);
    void startDrag(DragMode mode, Rml::Element* el, std::vector<Splitter> grabs);
    void onPointerMove(float mouseX, float mouseY);
    void onPointerUp();

    Lattice::ExportsView exports_;
    std::vector<Group*> groups_;
    Group* activeGroup_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rml::Element* container_ = nullptr;
    Rml::Element* rootEl_ = nullptr;
    Rml::ElementDocument* doc_ = nullptr;
    std::vector<MountedGroup> mounted_;
    std::vector<Handle> handles_;
    std::vector<CornerHandle> corners_;
    Rgui::EventScope docEvents_;
    Rgui::EventScope domEvents_;
    Rgui::EventScope handleEvents_;
    DragState drag_;
    float lastRootW_ = 0.0f, lastRootH_ = 0.0f;
    std::pair<Lattice::NodeId, uint64_t> pendingTransfer_{Lattice::InvalidNodeId, 0};
};

} // namespace RguiDock
