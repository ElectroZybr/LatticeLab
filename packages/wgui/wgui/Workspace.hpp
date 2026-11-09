#pragma once

#include <atomic>
#include <functional>

namespace Wgui {

// Keeps the Electron window of the workspace for one service run; run() ends when the window closes.
class Workspace final {
public:
    void run(const std::function<void()>& idle);
    void requestStop() noexcept { stopping_ = true; }

private:
    std::atomic<bool> stopping_{false};
};

}
