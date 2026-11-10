#pragma once

#include <cstdint>
#include <memory>

#include "RenderPass.hpp"
#include <wgpu/Resources.hpp>

#include <graphics/objects/Camera.hpp>
#include "Scene.hpp"
#include "ViewportArea.hpp"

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

private:
    void bindGroup();

    Scene& scene_;
    Wgpu::Device& device_;
    Camera* camera_ = nullptr;
    Wgpu::Buffer uniform_;
    std::unique_ptr<Wgpu::BindingSet> group_;
    uint64_t lightBufferVersion_ = 0;
};
