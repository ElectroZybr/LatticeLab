#pragma once

#include <lattice-tools/Value.hpp>
#include <string>

// Plain names: configuration addresses them as `Panel.tree-1`, and the catalog implementations are `Wgui::Panel`.

struct Panel { std::string kind; };

struct Group {
    std::string active;
    double left = 0;
    double top = 0;
    double right = 0;
    double bottom = 0;
    std::string tabs = "standard";
    std::string edge = "top";
    Lattice::Object collapsed;
};

// A window of the workspace.
struct Window {
    glm::vec2 position{0.f}; // screen coordinates in pixels
    bool placed = false;     // true once position is set or observed
    glm::vec2 size{0.f};     // normal window size in pixels
    std::string state = "normal";
    std::string reference; // the group of the main window this one returns to
    bool openWhenEmpty = false;
};
