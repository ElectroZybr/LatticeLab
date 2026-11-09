#pragma once

#include <atomic>
#include <functional>

class IOSubsystem;

namespace Wgui {

class Bridge;

// Keeps the Electron window of the workspace for one service run; run() ends when the window closes.
class Workspace final {
public:
    Workspace(Bridge& bridge, IOSubsystem& io);

    void run(const std::function<void()>& idle);
    void requestStop() noexcept { stopping_ = true; }

private:
    Bridge& bridge_;
    std::atomic<bool> stopping_{false};
};

}
