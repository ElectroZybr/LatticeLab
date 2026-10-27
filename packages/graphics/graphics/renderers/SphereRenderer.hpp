#pragma once

#include <cstddef>
#include <memory>

#include <transfer/Input.hpp>

#include <graphics/RenderPass.hpp>
#include <graphics/SceneObject.hpp>

/// What a sphere renderer draws, each a Dataset on the GPU: centers (columns x, y, z of
/// f32, ParticleSourceAPI::positions), optional kinds (u32) and the palette (vec4: rgb,
/// radius) the kinds index. Owned above the renderer.
struct SphereData {
    Transfer::Input& positions;
    Transfer::Input* kinds;
    Transfer::Input& palette;
};

/// How spheres are drawn (the `renderer` slot of Spheres): shader, layouts, bindings and
/// draw. Implementations differ in the look and the method, not in the data they take,
/// and build their programs on first use.
class SphereRenderer {
public:
    /// The data bound to the renderer for one object; the renderer recreates it when a
    /// version of the data changed. The object only keeps it.
    struct Binding { virtual ~Binding() = default; };

    virtual ~SphereRenderer() = default;

    /// Records the draw; returns the number of spheres drawn.
    virtual size_t draw(RenderPass& pass, const ViewState& view, const SphereData& data,
                        std::unique_ptr<Binding>& binding) = 0;
};
