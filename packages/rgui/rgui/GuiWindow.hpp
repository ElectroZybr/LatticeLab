#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include <shell/WindowAPI.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Surface.hpp>

#include "RmlRuntime.hpp"
#include "WgpuRenderer.hpp"

namespace Rml {
class Context;
class ElementDocument;
class EventListener;
} // namespace Rml

namespace Rgui {

/// One native window of the Rgui workspace: owns its Wgpu::Surface and Rml::Context,
/// sharing WgpuRenderer and RmlSession with Rgui::Host.
class GuiWindow final {
public:
    GuiWindow(Wgpu::Device& device, WindowAPI& window, WgpuRenderer& renderer, RmlSession& session, std::string name,
              std::filesystem::path documentPath = {});
    ~GuiWindow();

    GuiWindow(const GuiWindow&) = delete;
    GuiWindow& operator=(const GuiWindow&) = delete;

    WindowAPI& native() noexcept { return window_; }
    const WindowAPI& native() const noexcept { return window_; }
    bool shouldClose() const { return window_.shouldClose(); }
    bool wantsKeyboard() const;

    void processEvents();
    void render();

private:
    std::string contextName_;
    WindowAPI& window_;
    Wgpu::Surface surface_;
    WgpuRenderer& renderer_;
    RmlSession& session_;
    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* document_ = nullptr;
    std::unique_ptr<Rml::EventListener> demoListener_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    float scale_ = 1.0f;
};

} // namespace Rgui
