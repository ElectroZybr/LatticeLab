#pragma once

#include <functional>
#include <memory>
#include <vector>

#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>
#include <window-manager/FrameAPI.hpp>

#include "FrameTarget.hpp"
#include "TransformController.hpp"
#include "Viewport.hpp"

/// Draws viewports into one target, a frame per call: when to draw is the caller's call.
/// Owns the target and its depth (internal resources, not tree nodes) and the cursor of the
/// target, given in local coordinates to the topmost viewport under it; the controller of
/// that viewport's scene moves its camera.
class Render final : public FrameAPI {
public:
    Render(Wgpu::Device& device, std::unique_ptr<FrameTarget> target);

    FrameTarget& target() noexcept { return *target_; }

    void frame(float dt) override;

    /// Viewports drawn into the target, by layer; their scenes draw in the target's format.
    void setViewports(std::vector<Viewport*> viewports);

    /// Cursor in target pixels; exported as the cursor parameter.
    glm::vec2& cursor() noexcept { return cursor_; }

    /// Called when the viewport under the cursor changes (nullptr: none).
    void onHover(std::function<void(Viewport*)> callback) { onHover_ = std::move(callback); }

private:
    Wgpu::Device& device_;
    std::unique_ptr<FrameTarget> target_;
    std::unique_ptr<Wgpu::Texture> depth_;
    std::vector<Viewport*> viewports_;
    glm::vec2 cursor_{};
    Viewport* hovered_ = nullptr;
    std::function<void(Viewport*)> onHover_;

    void routeCursor(glm::uvec2 size);
};
