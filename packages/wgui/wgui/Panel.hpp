#pragma once

#include <lattice-tools/Value.hpp>
#include <string>

// Plain names: configuration addresses them as `Panel.tree-1`, and the catalog implementations are `Wgui::Panel`.

// An open panel: what it shows and its settings. Where it lies on the screen belongs to the layout.
struct Panel { std::string kind; };

// A window of the workspace.
struct Window {
    static constexpr double Unplaced = -1e9; // no position saved yet: 0 is a real one

    double x = Unplaced;
    double y = Unplaced;
    double width = 0;
    double height = 0;
    std::string state = "normal";
    std::string grid;        // the panels of the window, see web/src/gridText.js
    std::string background;  // the panel on the layer under the grid
    std::string reference;   // the group of the main window this one returns to
    Lattice::Array floating; // floating groups: "left top width height grid"
};
