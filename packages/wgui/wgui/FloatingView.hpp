#pragma once

#include <string>

// A window-level floating window view (toast stack, non-modal tool window) a package adds to Wgui.
struct FloatingView {
    std::string web;
    std::string kind;
};
