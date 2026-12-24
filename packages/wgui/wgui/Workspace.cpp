#include "Workspace.hpp"
#include "Bridge.hpp"
#include "platform/Platform.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <lattice-tools/Exception.hpp>
#include <string_view>
#include <thread>

namespace Wgui {
namespace {
using Error = Lattice::Exception<Workspace>;
namespace fs = std::filesystem;

// Majors verified with the workspace; a new one is added after it is checked.
constexpr std::array SupportedElectron = {std::string_view{"electron43"}, std::string_view{"electron42"}};

constexpr auto Poll = std::chrono::milliseconds(16);
constexpr auto StopTimeout = std::chrono::seconds(2);

// Wgui in the application root, laid out as the release: a build is run from there too.
fs::path moduleRoot() { return Platform::applicationDirectory() / "packages" / "wgui"; }

fs::path findElectron() {
    if (const char* chosen = std::getenv("WGUI_ELECTRON")) return chosen;
    for (const auto name : SupportedElectron)
        if (auto found = Platform::findExecutable(std::string(name))) return *found;
    throw Error("Electron 42 or 43 not found: install electron43 or set WGUI_ELECTRON to its executable");
}
}

Workspace::Workspace(Bridge& bridge, std::function<void()> onWindowClosed)
    : bridge_(bridge), onWindowClosed_(std::move(onWindowClosed)),
      placementScript_(moduleRoot() / "wgui" / "platform" / "kwin-placement.js") {}

Workspace::~Workspace() = default;

void Workspace::run(const std::function<void()>& idle) {
    if (stopping_) return;
    const auto root = moduleRoot();
    const auto page = root / "web" / "index.html";
    if (!fs::is_regular_file(page))
        throw Error("Wgui web resources not found: {}. Run xmake build -y Wgui.web", page.string());

    Platform::Process electron(findElectron(), {(root / "electron" / "main.cjs").string()},
                               {{"WGUI_URL", bridge_.url()},
                                {"WGUI_TOKEN", bridge_.token()},
                                {"WGUI_HANDLES", bridge_.handles()},
                                {"WGUI_WEB", (root / "web").string()},
                                {"WGUI_ROOT", Platform::applicationDirectory().string()}});
    electronPid_.store(electron.pid());
    while (electron.running() && !stopping_) {
        idle();
        std::this_thread::sleep_for(Poll);
    }
    electronPid_.store(0);
    if (!stopping_) {
        if (electron.exitCode() != 0) throw Error("Electron exited with code {}", electron.exitCode());
        windowClosed_.store(true);
        return;
    }

    // The destructor kills what has not stopped by itself.
    electron.terminate();
    const auto deadline = std::chrono::steady_clock::now() + StopTimeout;
    while (electron.running() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(Poll);
}

void Workspace::maintain() {
    bridge_.tick();
    if (const int pid = electronPid_.load(); pid > 0) {
        if (!placement_ || placementPid_ != pid) {
            placement_.reset();
            placementPid_ = pid;
            placement_ = Platform::startPlacement(
                placementScript_, pid,
                {[this](const std::string& window) { return bridge_.windowBox(window); },
                 [this](const std::string& window, double x, double y) { bridge_.moveWindow(window, x, y); }});
        }
        if (placement_) placement_->poll();
    } else if (placement_) {
        placement_.reset();
        placementPid_ = 0;
    }
    bridge_.frame();
    if (windowClosed_.exchange(false) && onWindowClosed_) onWindowClosed_();
}
}
