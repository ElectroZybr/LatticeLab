#pragma once

#include <atomic>
#include <functional>

namespace Wgui {

class Bridge;

// Keeps the Electron window of the workspace for one service run; run() ends when the window closes.
class Workspace final {
public:
    explicit Workspace(Bridge& bridge);

    void run(const std::function<void()>& idle);
    void requestStop() noexcept { stopping_ = true; }

private:
    Bridge& bridge_;
    std::atomic<bool> stopping_{false};
};
}
