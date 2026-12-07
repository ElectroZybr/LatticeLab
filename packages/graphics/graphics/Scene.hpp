#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

#include <lattice-tools/Color.hpp>

#include <graphics/objects/Light.hpp>
#include "RenderLayout.hpp"
#include "SceneObject.hpp"

class TransformController;

/// Lights of a scene on the GPU (group 0, binding 1): the header, then `count` records.
/// WGSL mirrors both (`Lights` in the lit shaders).
struct LightsHeader {
    glm::vec4 ambient; // rgb
    glm::uvec4 count;  // x
};

struct LightRecord {
    glm::vec4 position; // point: xyz position, w 1; directional: xyz direction of the rays, w 0
    glm::vec4 color;    // rgb × intensity, w range (point)
};

/// One world: the objects, their lights and the cameras viewports look through. Its GPU
/// data is shared by every viewport of it; the pipelines of its objects build on its layout,
/// so every target it is drawn into has the layout's color format.
class Scene final {
public:
    explicit Scene(Wgpu::Device& device, Wgpu::TextureFormat colorFormat = Wgpu::TextureFormat::BGRA8Unorm);

    RenderLayout& layout() noexcept { return layout_; }

    /// Objects drawn in order; composition assigns the current set.
    void setObjects(std::vector<SceneObject*> objects) { objects_ = std::move(objects); }
    const std::vector<SceneObject*>& objects() const noexcept { return objects_; }

    /// Lights of the scene (its children in the tree); composition assigns the current set.
    void setLights(std::vector<Light*> lights) { lights_ = std::move(lights); }
    const std::vector<Light*>& lights() const noexcept { return lights_; }

    /// Write the lights; the buffer grows with them, and its version with the buffer.
    void uploadLights();
    Wgpu::Buffer& lightBuffer() noexcept { return *lightBuffer_; }
    uint64_t lightBufferVersion() const noexcept { return lightBufferVersion_; }

    /// Light reaching every surface from all sides.
    glm::vec3 ambient{0.12f};

    /// What a frame of the scene shows where nothing is drawn.
    Lattice::Rgb background = Lattice::Rgb::hex(0x1b1b1f);

    /// Moves the camera of the viewport under the cursor (the `controller` slot); null: cameras move only by code.
    TransformController* controller = nullptr;

private:
    Wgpu::Device& device_;
    RenderLayout layout_;
    std::vector<SceneObject*> objects_;
    std::vector<Light*> lights_;
    std::unique_ptr<Wgpu::Buffer> lightBuffer_;
    size_t lightCapacity_ = 0;
    uint64_t lightBufferVersion_ = 0;
    std::vector<std::byte> lightBytes_;
};
