#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <graphics/GpuMesh.hpp>
#include <graphics/Material.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/SceneObject.hpp>

/// Surface, geometric frame and triangle overlay. The frame has one switch, color and width for every geometric
/// edge; its mode chooses visible lines, visible + dashed hidden lines, or identical solid lines on both sides.
struct MeshStyle {
    /// "shaded" — lit, "flat" — without light, "none" — no surface; its lines are still visible or hidden.
    std::string surface = "shaded";
    bool edges = false;
    std::string edgeMode = "visible"; // "visible", "hidden-dashed", "hidden-solid"
    bool triangles = false;
    bool xray = false;
    float xrayOpacity = 0.3f;
    bool cullBack = true;

    Lattice::Rgb fillColor = Lattice::Rgb::hex(0xf2f2f5);
    Lattice::Rgb edgeColor = Lattice::Rgb::hex(0x0d0f12);
    float edgeWidth = 1.5f;
    float dashLength = 8.0f;
    float creaseAngle = 30.0f;

    Lattice::Rgb triangleColor = Lattice::Rgb::hex(0x14171a);
    float triangleWidth = 1.0f;

    bool lit() const noexcept { return surface == "shaded"; }
    /// The frame draws visible lines (bit 0), optionally also hidden ones (bit 1).
    uint32_t lineMask() const noexcept { return !edges ? 0u : edgeMode == "visible" ? 1u : 3u; }
    bool filled() const noexcept { return surface != "none"; }
    /// Opacity of the surface over a material of `opacity`: the material's when lit, x-ray caps it.
    float opacity(float material) const noexcept {
        const float own = lit() ? material : 1.0f;
        return xray ? std::min(own, xrayOpacity) : own;
    }
    /// Blends over what is behind it: drawn after the opaque objects.
    bool transparent(float material) const noexcept { return !filled() || opacity(material) < 1.0f; }
};

/// How meshes are drawn (the `renderer` slot of a mesh object): shader, layouts, bindings
/// and draws. Implementations build their programs on first use.
class MeshRenderer {
public:
    /// The data bound to the renderer for one object (its uniform and bind group); the
    /// renderer recreates it when the mesh buffers changed. The object only keeps it.
    struct Binding { virtual ~Binding() = default; };

    virtual ~MeshRenderer() = default;

    virtual void draw(RenderPass& pass, const ViewState& view, GpuMesh& mesh, const Material& material,
                      const MeshStyle& style, const glm::mat4& model, std::unique_ptr<Binding>& binding) = 0;
};
