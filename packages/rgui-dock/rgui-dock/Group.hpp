#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>

#include "Panel.hpp"

namespace RguiDock {

inline constexpr std::array<std::string_view, 4> GroupSides{"left", "top", "right", "bottom"};

/// Rectangular panel group in normalized [0, 1] window coordinates, with configurable tab bar and edge.
struct Group {
    std::string name;
    std::string active;
    double left = 0.0;
    double top = 0.0;
    double right = 1.0;
    double bottom = 1.0;
    std::array<Lattice::ExportId, 4> sideExports{Lattice::InvalidExportId, Lattice::InvalidExportId,
                                                 Lattice::InvalidExportId, Lattice::InvalidExportId};
    Lattice::ExportId activeExport = Lattice::InvalidExportId;
    Lattice::ExportId collapsedExport = Lattice::InvalidExportId;
    std::string nodePath;
    std::string tabs = "standard";
    std::string edge = "top";
    bool collapsed = false;
    double expandedSpan = 0.0;
    int collapsedSide = -1;
    std::vector<Panel*> panels;
    const std::vector<Group*>* siblings = nullptr;

    std::array<double, 4> sides() const noexcept { return {left, top, right, bottom}; }
    int edgeAxis() const noexcept { return (edge == "left" || edge == "right") ? 0 : 1; }
    bool trailingEdge() const noexcept { return edge == "right" || edge == "bottom"; }

    void setSide(int index, double value) noexcept {
        switch (index) {
        case 0: left = value; break;
        case 1: top = value; break;
        case 2: right = value; break;
        case 3: bottom = value; break;
        default: break;
        }
    }

    Panel* activePanel() const noexcept {
        for (Panel* panel : panels)
            if (panel && panel->name == active) return panel;
        return panels.empty() ? nullptr : panels.front();
    }
};

} // namespace RguiDock
