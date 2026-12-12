#pragma once

#include <atomic>
#include <functional>
#include <vector>

#include <actions/ActionRouter.hpp>
#include <wgpu/Device.hpp>

#include "GuiWindow.hpp"
#include "RmlRuntime.hpp"
#include "WgpuRenderer.hpp"

namespace Rgui {

/// Host service of the Rgui root branch: owns the shared WebGPU UI renderer and RmlUi session,
/// pumps events across all GuiWindow children, and drives the shared ActionRouter.
class Host final {
public:
    Host(Wgpu::Device& device, ActionRouter& router);
    ~Host();

    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    WgpuRenderer& renderer() noexcept { return renderer_; }
    RmlSession& session() noexcept { return session_; }

    void setWindows(std::vector<GuiWindow*> windows) { windows_ = std::move(windows); }
    void setInputs(std::vector<InputAPI*> inputs);

    void run(const std::function<void()>& idle);
    void requestStop() { stop_ = true; }

private:
    ActionRouter& router_;
    WgpuRenderer renderer_;
    RmlSession session_;
    std::vector<GuiWindow*> windows_;
    std::vector<InputAPI*> inputs_;
    std::atomic<bool> stop_{false};
};

} // namespace Rgui
