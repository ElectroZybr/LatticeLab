#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace Wgui::Platform {

struct WindowBox { double x, y, width, height; };

struct PlacementCallbacks {
    std::function<std::optional<WindowBox>(const std::string& window)> saved;
    std::function<void(const std::string& window, double x, double y)> moved;
};

// Keeps window positions in a session where the toolkit cannot; callbacks run inside poll().
class Placement {
public:
    virtual ~Placement() = default;
    virtual void poll() = 0;
};

}
