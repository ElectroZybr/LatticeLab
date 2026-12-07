#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include <glm/vec2.hpp>
#include "RenderPass.hpp"
#include <wgpu/CommandList.hpp>
#include <wgpu/Resources.hpp>

#include <graphics/objects/Camera.hpp>
#include "Scene.hpp"
#include "ViewportArea.hpp"

/// Non-owning capture tap attached to a Viewport (held via weak_ptr so closing either side is safe).
struct ViewportCapture {
    /// When set, asks the owning TextureTarget (e.g. SceneFrames) to render at this exact resolution.
    std::optional<glm::uvec2> size;
    /// Called inside Render::frame() after pass.end() and before commands.submit().
    std::function<void(Wgpu::CommandList&, Wgpu::Texture&)> onFrame;
    /// Called immediately after commands.submit() so async readback (mapReadAsync) can start legally.
    std::function<void()> onSubmitted;
};

/// A view of a scene through one of its cameras: an area of a target. Owns group 0 of
/// every object pipeline (its camera, the lights of the scene), so one object is drawn by
/// several viewports with different cameras. Opaque objects are drawn first, then the
/// transparent ones, each in order.
class Viewport final : public ViewportArea {
public:
    explicit Viewport(Scene& scene);

    /// Write the camera and record every object of the scene into its rectangle; nothing without a camera.
    void render(RenderPass& pass, glm::uvec2 surfaceSize);

    Scene& scene() const noexcept { return scene_; }

    /// The camera it looks through (its focus among the cameras of the scene); composition assigns it.
    void setCamera(Camera* camera) noexcept { camera_ = camera; }
    Camera* camera() const noexcept { return camera_; }

    /// Optional capture tap sharing frames already rendered by this viewport's target.
    void setCapture(std::weak_ptr<ViewportCapture> capture) noexcept { capture_ = std::move(capture); }
    std::shared_ptr<ViewportCapture> capture() const noexcept { return capture_.lock(); }

private:
    void bindGroup();

    Scene& scene_;
    Wgpu::Device& device_;
    Camera* camera_ = nullptr;
    Wgpu::Buffer uniform_;
    std::unique_ptr<Wgpu::BindingSet> group_;
    uint64_t lightBufferVersion_ = 0;
    std::weak_ptr<ViewportCapture> capture_;
};
