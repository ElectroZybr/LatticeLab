#pragma once

#include <string>

// A panel view a package adds to Wgui: its catalog declares one implementation of this API per panel.
// `web` is the folder of the package's built web module from the application root (WGUI_PANELS of wgui.panels),
// `kind` is the panel kind exported by its `panels.js`.
struct PanelView {
    std::string web;
    std::string kind;
};
