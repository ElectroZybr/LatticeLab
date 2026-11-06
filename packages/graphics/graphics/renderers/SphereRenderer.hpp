#pragma once

#include <cstddef>
#include <memory>

#include <glm/vec4.hpp>
#include <transfer/Input.hpp>

#include <graphics/Attribute.hpp>
#include <graphics/Material.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/SceneObject.hpp>

/// How spheres look: where center, kind, radius and color of an element come from, and
/// the object's material. Radius = attribute (1 without one) × radius scale; color =
/// material color × attribute color (white without one). WGSL mirrors it as `Look`.
struct SphereLook {
    Attribute x, y, z, kind, radius, color;
    Material material;
    glm::vec4 scale{0.5f, 0.0f, 0.0f, 0.0f}; // x — radius scale
    glm::uvec4 rows{0};                      // words of the rows: x — of the elements, y — of the table
};

static_assert(sizeof(SphereLook) == 176);

/// What a sphere renderer draws: blocks of columns on the GPU — the elements (a row per
/// sphere) and the table they may index — and how they look. Owned above the renderer.
struct SphereData {
    std::shared_ptr<const Transfer::ReadLease> elements; // a version of the elements' first field
    std::shared_ptr<const Transfer::ReadLease> second;   // a version of their second field, or none
    size_t rows; // instances to draw: the capacity of the elements' version; rows past its own are skipped
    std::shared_ptr<const Transfer::ReadLease> table; // a version of the table, or none
    const SphereLook& look;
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

    /// Records the draw; returns the number of instances drawn (rows rounded up to four).
    virtual size_t draw(RenderPass& pass, const ViewState& view, const SphereData& data,
                        std::unique_ptr<Binding>& binding) = 0;
};
