#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <Lattice/kernel/ExportsView.hpp>
#include <rgui/ViewAPI.hpp>

#include "Group.hpp"

namespace Rml {
class EventListener;
}

namespace RguiDock {

/// C++ docking compositor implementing Rgui::ViewAPI: lays out Group children with Lattice &-linked
/// boundaries, renders configurable tab headers, mounts active Panel views, and supports live splitter drag.
class Dock final : public Rgui::ViewAPI {
public:
    explicit Dock(ExportsView exports = {});
    ~Dock() override;

    Dock(const Dock&) = delete;
    Dock& operator=(const Dock&) = delete;

    std::string_view title() const override { return "LatticeLab"; }
    std::filesystem::path stylesheet() const override;

    void setGroups(std::vector<Group*> groups);

    void mount(Rml::Element& container) override;
    void unmount() override;
    void update(float dt) override;

    // Internal callbacks invoked by RmlUi event listeners.
    void onGroupFocus(Group* group);
    void onTabClick(Group* group, const std::string& panelName);
    void onSplitterDown(size_t splitterIndex, Rml::Element* splitterEl);
    void onPointerMove(float mouseX, float mouseY);
    void onPointerUp();

private:
    struct Splitter {
        int axis = 0; // 0 = vertical divider (moves X), 1 = horizontal divider (moves Y)
        double position = 0.0;
        double start = 0.0;
        double end = 1.0;
        std::vector<std::pair<Group*, Group*>> pairs;
        Rml::Element* dividerEl = nullptr;
        Rml::Element* element = nullptr;
    };

    struct MountedGroup {
        Group* group = nullptr;
        Rml::Element* rootEl = nullptr;
        Rml::Element* bodyEl = nullptr;
        Panel* mountedPanel = nullptr;
        Rgui::ViewAPI* mountedView = nullptr;
        std::array<double, 4> sides{};
        std::string active;
        std::string tabs;
        std::string edge;
        uint64_t groupVersion = 0;
        std::vector<std::pair<Panel*, std::string>> panelLabels;
    };

    struct DragState {
        bool active = false;
        int axis = 0;
        std::array<double, 2> range{0.0, 1.0};
        std::vector<std::pair<Group*, int>> targets; // (group, sideIndex)
        Rml::Element* splitterEl = nullptr;
    };

    bool structureChanged() const;
    bool geometryChanged() const;
    void rebuild();
    void applyGeometry();
    void rebuildSplitters();
    void clearListeners();

    ExportsView exports_;
    std::vector<Group*> groups_;
    Group* activeGroup_ = nullptr;
    Rml::Element* container_ = nullptr;
    Rml::Element* rootEl_ = nullptr;
    Rml::ElementDocument* doc_ = nullptr;
    std::vector<MountedGroup> mounted_;
    std::vector<Splitter> splitters_;
    std::vector<std::pair<Rml::Element*, std::unique_ptr<Rml::EventListener>>> elementListeners_;
    std::unique_ptr<Rml::EventListener> docMoveListener_;
    std::unique_ptr<Rml::EventListener> docUpListener_;
    DragState drag_;
    bool forceRebuild_ = true;
};

} // namespace RguiDock
