#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>

namespace Wgui {

namespace Platform {
class Placement;
}

class Bridge;

// Keeps the Electron window of the workspace for one service run; run() ends when the window closes.
class Workspace final {
public:
    explicit Workspace(Bridge& bridge, std::function<void()> onWindowClosed = {});
    ~Workspace();

    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    void run(const std::function<void()>& idle);
    void maintain();
    void requestStop() noexcept { stopping_ = true; }

private:
    Bridge& bridge_;
    std::function<void()> onWindowClosed_;
    std::filesystem::path placementScript_;
    std::atomic<int> electronPid_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> windowClosed_{false};
    int placementPid_ = 0;
    std::unique_ptr<Platform::Placement> placement_;
};
}
