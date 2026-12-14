#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/TreeView.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ViewAPI.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Surface.hpp>
#include <window-manager/FrameAPI.hpp>
#include <window-manager/WindowAPI.hpp>

#include "RmlRuntime.hpp"
#include "ThemeStyle.hpp"
#include "WgpuRenderer.hpp"

namespace Rml {
class Context;
class Element;
class ElementDocument;
}

namespace Rgui {

class MenuRenderer;
class Runtime;
struct ShellServices;

struct FrameMetrics {
    double tickMs = 0.0, frameMs = 0.0, peakMs = 0.0;
    uint64_t renderedFrames = 0, skippedFrames = 0;
    void resetPeak() noexcept { peakMs = 0.0; }
};

class FramePacer final {
public:
    using Clock = std::chrono::steady_clock;

    void markDirty() noexcept { dirty_ = true; }
    bool shouldRender(bool contentNeedsRedraw, uint64_t themeRev, uint64_t texRev, double rmlNextDelaySec,
                      Clock::time_point now) const noexcept;
    void recordSkipped(double tickMs) noexcept;
    void recordRendered(double tickMs, double frameMs, uint64_t themeRev, uint64_t texRev, double rmlNextDelaySec,
                        Clock::time_point now) noexcept;
    const FrameMetrics& metrics() const noexcept { return metrics_; }
    void resetPeak() noexcept { metrics_.resetPeak(); }

private:
    bool dirty_ = true, timerArmed_ = false;
    Clock::time_point nextTimer_{};
    uint64_t lastThemeRev_ = 0, lastTexRev_ = 0;
    FrameMetrics metrics_{};
};

class Stage final : public FrameAPI, public PanelHost {
public:
    Stage(Wgpu::Device& device, WindowAPI& window, WgpuRenderer& renderer, RmlSession& session, std::string name,
          ThemeSync* theme = nullptr, const uint64_t* textureRevision = nullptr, Runtime* runtime = nullptr);
    ~Stage() override;

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    WindowAPI& native() noexcept { return window_; }
    const WindowAPI& native() const noexcept { return window_; }
    bool wantsKeyboard() const;
    bool header() const noexcept { return header_; }
    bool& headerRef() noexcept { return header_; }
    void setHeader(bool enabled);
    void setBar(Lattice::NodeId barGroup);
    void syncBar(Lattice::NodeId ownerId);
    void setContent(ViewAPI* view);
    void setShellServices(ShellServices services);
    const FrameMetrics& metrics() const noexcept { return pacer_.metrics(); }
    void resetPeakMetrics() noexcept { pacer_.resetPeak(); }

    void screenshot(const std::filesystem::path& path, std::optional<std::string_view> target = std::nullopt,
                    std::optional<std::string_view> rect = std::nullopt);

    // FrameAPI
    InputCapture processEvents(std::span<const WindowEvent> events) override;
    void frame(float dt) override;

    // PanelHost
    void setTitle(std::string_view title) override { window_.setTitle(title); }
    void attachStylesheet(const std::filesystem::path& file) override;
    void openContextMenu(glm::vec2 pos, Lattice::NodeId exportGroup) override;
    void openContextMenu(glm::vec2 pos, std::span<const ContextMenuItem> items) override;
    void setPointerLock(bool locked) override { window_.setPointerLock(locked); }
    void requestRedraw() override { pacer_.markDirty(); }

private:
    ThemeSync& activeTheme() noexcept { return theme_ ? *theme_ : fallbackTheme_; }
    WindowHit hitTest(glm::vec2 pt) const;

    std::string contextName_;
    WindowAPI& window_;
    Wgpu::Surface surface_;
    WgpuRenderer& renderer_;
    RmlSession& session_;
    Runtime* runtime_ = nullptr;
    ThemeSync fallbackTheme_;
    ThemeSync* theme_ = nullptr;
    const uint64_t* textureRevision_ = nullptr;
    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* document_ = nullptr;
    Rml::Element *headerEl_ = nullptr, *contentEl_ = nullptr;
    ViewAPI* content_ = nullptr;
    Lattice::TreeView tree_;
    Lattice::NodeId barGroup_ = Lattice::InvalidNodeId;
    EventScope headerEvents_;
    std::unique_ptr<MenuRenderer> menu_;
    std::vector<std::filesystem::path> extraSheets_;
    uint64_t appliedThemeRev_ = 0;
    uint64_t appliedLocaleRev_ = 0;
    bool header_ = false;
    bool frameless_ = false;
    glm::vec2 lastCursor_{};
    bool resizeCursorActive_ = false;
    uint32_t width_ = 0, height_ = 0;
    float scale_ = 1.0f;
    FramePacer pacer_;
};

} // namespace Rgui
