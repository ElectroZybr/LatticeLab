#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <chrono>
#include <cstdint>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Value.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <wgui/platform/Placement.hpp>

class ActionRouter;

namespace Lattice {
class Document;
class DocumentIO;
}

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
    // Where Electron's main process takes shared GPU buffers of frames (WGUI_HANDLES); empty — not on this OS.
    const std::string& handles() const noexcept;

    // The geometry of the selected layout; host thread.
    Lattice::ParamResult loadLayout(Lattice::DocumentIO& io, const std::filesystem::path& file);
    Lattice::Document captureLayout() const;
    int64_t layoutChanges() const noexcept;

    // View localization catalogs across package, project, and user config layers; host thread.
    void useLocales(Lattice::DocumentIO& io, std::string fallback = "en");
    std::string locale() const;
    Lattice::ParamResult setLocale(std::string_view code);
    std::vector<std::string> localeChoices() const;
    void reloadLocales();

    // Layered title/panel/group bar configs across package, project, and user layers; host thread.
    void useBars(Lattice::DocumentIO& io, std::vector<std::filesystem::path> roots = {});
    void reloadBars();

    // Layered icon image assets across package, project, and user layers; host thread.
    void useIcons(std::vector<std::filesystem::path> roots = {});
    void reloadIcons();

    // Positions the windows cannot report themselves; host thread.
    std::optional<Platform::WindowBox> windowBox(const std::string& name) const;
    void moveWindow(const std::string& name, double x, double y);
    void reportWindowState(const std::string& name, const Lattice::Value& state,
                           std::optional<int64_t> revision = std::nullopt,
                           const std::optional<Lattice::Value>& groupMinimum = std::nullopt);
    void newWindow();
    void removeWindow(const std::string& name);
    void windowCommand(const std::string& name, std::string_view command);
    void addPanel(const std::string& name, const std::string& kind, const std::string& group,
                  const std::string& window);
    void removePanel(const std::string& name);
    void arrange(const Lattice::Value& spec);
    Lattice::Value foldBoundary(const Lattice::Value& spec);
    bool toggleFold(const std::string& group, const std::string& side, int64_t layoutEdits, int64_t layoutRevision);
    bool snapBoundary(int64_t id, int64_t source, double value, const std::string& gesture = {});

    struct ScreenshotRect {
        double x = 0;
        double y = 0;
        double width = 0;
        double height = 0;
    };
    struct ScreenshotResult {
        std::string path;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    /// Captures a window, visible panel, or region to `path` (.png, .jpg/.jpeg, .bmp, .tga).
    ScreenshotResult screenshot(const std::string& path, std::optional<std::string> target = std::nullopt,
                                std::optional<ScreenshotRect> rect = std::nullopt,
                                std::chrono::milliseconds timeout = std::chrono::seconds(10));
    std::string activatePanel(const std::string& kind, const std::string& group, const std::string& window,
                              bool newInstance);
    void closePanel(const std::string& name, int64_t generation);
    int64_t selectedNode() const;
    Lattice::ParamResult setSelected(int64_t id);
    bool hasSelected() const;
    std::string selectedPath() const;

    void tick();
    // Host thread, once per tick of the frame loop after tick(): the binds read the input, frame sources draw, frames
    // go to the pages.
    void frame();
    // The tick of the frame loop: the fastest screen among the open streams of frames.
    std::chrono::steady_clock::duration period() const;

    double tickMs = 0; // the last tick
    double peakMs = 0; // the longest tick of the last second
    int64_t snapPx = 8;
    Lattice::ParamResult setSnapPx(int64_t value);

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
