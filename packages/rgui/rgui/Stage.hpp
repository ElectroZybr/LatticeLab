#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include <shell/WindowAPI.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Surface.hpp>

#include "RmlRuntime.hpp"
#include "ViewAPI.hpp"
#include "WgpuRenderer.hpp"

namespace Rml {
class Context;
class Element;
class ElementDocument;
} // namespace Rml

namespace Rgui {

/// Top-level native window stage: owns Wgpu::Surface and Rml::Context, hosts an optional
/// window header bar and mounts a ViewAPI into its content area.
class Stage final {
public:
    Stage(Wgpu::Device& device, WindowAPI& window, WgpuRenderer& renderer, RmlSession& session, std::string name);
    ~Stage();

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    WindowAPI& native() noexcept { return window_; }
    const WindowAPI& native() const noexcept { return window_; }
    bool shouldClose() const { return window_.shouldClose(); }
    bool wantsKeyboard() const;

    bool header() const noexcept { return header_; }
    void setHeader(bool enabled);

    void setContent(ViewAPI* view);

    void processEvents();
    void render(float dt);

private:
    std::string contextName_;
    WindowAPI& window_;
    Wgpu::Surface surface_;
    WgpuRenderer& renderer_;
    RmlSession& session_;
    Rml::Context* context_ = nullptr;
    Rml::ElementDocument* document_ = nullptr;
    Rml::Element* headerEl_ = nullptr;
    Rml::Element* contentEl_ = nullptr;
    ViewAPI* content_ = nullptr;
    bool header_ = false;
    uint64_t paletteHash_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    float scale_ = 1.0f;
};

} // namespace Rgui
