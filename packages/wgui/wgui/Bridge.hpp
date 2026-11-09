#pragma once

#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Value.hpp>
#include <memory>
#include <string>

namespace Wgui {

class LayoutStore;

// Serves the GUI clients: requests and subscriptions run on the host thread, in tick().
class Bridge final {
public:
    Bridge(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root);
    ~Bridge();

    Bridge(const Bridge&) = delete;
    Bridge& operator=(const Bridge&) = delete;

    std::string url() const;
    const std::string& token() const noexcept;

    // The windows and panels at startup; host thread, before the first client.
    void setComposition(const Lattice::Object& composition);
    void setLayoutStore(LayoutStore store);

    void tick();

    double tickMs = 0; // the last tick
    double peakMs = 0; // the longest tick of the last second

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
