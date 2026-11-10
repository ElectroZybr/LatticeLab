#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Value.hpp>
#include <memory>
#include <optional>
#include <string>
#include <wgui/platform/Placement.hpp>

class ActionRouter;

namespace Wgui {

class PageInput;

// Serves the GUI clients: requests and subscriptions run on the host thread, in tick().
class Bridge final {
public:
    // The page's keys and mouse go to `input`; `router` turns them into binds every tick.
    Bridge(Lattice::NodeSystem& nodes, Lattice::NodeId root, ActionRouter& router, PageInput& input);
    ~Bridge();

    Bridge(const Bridge&) = delete;
    Bridge& operator=(const Bridge&) = delete;

    std::string url() const;
    const std::string& token() const noexcept;

    // The windows and panels at startup; host thread, before the first client.
    void setComposition(const Lattice::Object& composition);

    // Positions the windows cannot report themselves; host thread.
    std::optional<Platform::WindowBox> windowBox(const std::string& name) const;
    void moveWindow(const std::string& name, double x, double y);

    void tick();

    double tickMs = 0; // the last tick
    double peakMs = 0; // the longest tick of the last second

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
