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

/// How a mesh is displayed, along independent axes as in CAD: the surface (`fillColor` lit by the object's material,
/// the flat fill or none), two classes of lines — the contour (creases sharper than `creaseAngle`, silhouettes,
/// boundaries) and tangent edges (where faces meet smoothly) — each visible, hidden (dashed in `hiddenColor`) or both,
/// the triangles of the mesh, and x-ray (the surface see-through whatever its material).
struct MeshStyle {
    /// "shaded" — lit, "flat" — without light, "none" — no surface; its lines are still visible or hidden.
    std::string surface = "shaded";
    /// Lines of a class: "none", "visible", "hidden", "all".
    std::string edges = "none";
    /// Only meshes that know their faces have them (SdfMesher).
    std::string tangentEdges = "none";
    /// Visible tangent edges as a thin dash-dot line.
    bool tangentPhantom = false;
    bool triangles = false;
    bool xray = false;
    float xrayOpacity = 0.3f;
    bool cullBack = true;

    Lattice::Rgb fillColor = Lattice::Rgb::hex(0xf2f2f5);
    Lattice::Rgb edgeColor = Lattice::Rgb::hex(0x0d0f12);
    float edgeWidth = 1.5f;
    Lattice::Rgb hiddenColor = Lattice::Rgb::hex(0x73787f);
    float hiddenWidth = 1.0f;
    float dashLength = 8.0f;
    float creaseAngle = 30.0f;

    Lattice::Rgb triangleColor = Lattice::Rgb::hex(0x14171a);
    float triangleWidth = 1.0f;

    bool lit() const noexcept { return surface == "shaded"; }
    /// Which parts of a class of lines are drawn: bit 0 — visible, bit 1 — hidden.
    static uint32_t lines(const std::string& choice) noexcept {
        return choice == "visible" ? 1u : choice == "hidden" ? 2u : choice == "all" ? 3u : 0u;
    }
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
