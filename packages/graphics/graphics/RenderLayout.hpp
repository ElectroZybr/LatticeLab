#pragma once

#include <array>
#include <cstdint>

#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

#include "LightingModel.hpp"

/// What every program drawing into one surface agrees on: color and depth formats, the
/// camera group (bind group 0, owned by each viewport) and the lighting model. Shared by
/// the viewports and scene objects of a window.
class RenderLayout final {
public:
    RenderLayout(Wgpu::Device& device, Wgpu::TextureFormat colorFormat,
                 Wgpu::TextureFormat depthFormat = Wgpu::TextureFormat::Depth32Float)
        : device_(device), colorFormat_(colorFormat), depthFormat_(depthFormat),
          camera_(device, CameraEntries, "camera") {}

    Wgpu::Device& device() const noexcept { return device_; }

    Wgpu::TextureFormat colorFormat() const noexcept { return colorFormat_; }

    Wgpu::TextureFormat depthFormat() const noexcept { return depthFormat_; }

    /// Group 0 of every scene pipeline, owned by each viewport: binding 0 — the camera
    /// uniform (CameraUniform), binding 1 — the lights of the scene (LightsHeader and
    /// LightRecord, Viewport.hpp). Pipelines that do not light ignore binding 1.
    Wgpu::BindingLayout& camera() noexcept { return camera_; }

    /// The lighting model of the window (the `lighting` slot); null: lit programs draw
    /// nothing. A new model grows the version, and renderers rebuild their programs.
    void setLighting(LightingModel* lighting) {
        if (lighting == lighting_) return;
        lighting_ = lighting;
        ++lightingVersion_;
    }
    LightingModel* lighting() const noexcept { return lighting_; }
    uint64_t lightingVersion() const noexcept { return lightingVersion_; }

private:
    static constexpr std::array<Wgpu::LayoutEntry, 2> CameraEntries{{
        {.binding = 0, .type = Wgpu::BindingType::Uniform},
        {.binding = 1, .type = Wgpu::BindingType::ReadOnlyStorage},
    }};

    Wgpu::Device& device_;
    Wgpu::TextureFormat colorFormat_;
    Wgpu::TextureFormat depthFormat_;
    Wgpu::BindingLayout camera_;
    LightingModel* lighting_ = nullptr;
    uint64_t lightingVersion_ = 0;
};
