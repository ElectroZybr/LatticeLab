#pragma once

#include <string>

// Panels a package adds to Wgui: its catalog declares an implementation of this API, and Wgui keeps one child
// per implementation, named after the package. `web` is the folder of the built module from the application root,
// WGUI_PANELS of the rule wgui.panels: its `panels.js` exports `panels`, an array of { kind, title, icon, view, underlay }.
struct PanelSet { std::string web; };
