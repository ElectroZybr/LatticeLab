#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <Lattice/kernel/Consts.hpp>

#include "Panel.hpp"

namespace RguiDock {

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
    std::string tabs = "standard";
    std::string edge = "top";
    bool collapsed = false;
    std::vector<Panel*> panels;
    uint64_t version = 0;

    std::array<double, 4> sides() const noexcept { return {left, top, right, bottom}; }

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
