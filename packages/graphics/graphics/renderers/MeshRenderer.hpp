#pragma once

#include <memory>
#include <string>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <graphics/GpuMesh.hpp>
#include <graphics/Material.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/SceneObject.hpp>

/// How a mesh is displayed (its surface is the object's material). `display` is one of the
/// CAD modes: "shaded", "shaded-edges",
/// "hidden-removed", "hidden-visible", "wireframe". The lines are the shape's edges —
/// creases sharper than `creaseAngle`, silhouettes and boundaries — not its triangles
/// (those are `triangles`).
struct MeshStyle {
    enum class Mode { Shaded, ShadedEdges, HiddenRemoved, HiddenVisible, Wireframe };

    std::string display = "shaded";
    bool cullBack = true;

    Lattice::Rgb fillColor = Lattice::Rgb::hex(0xf2f2f5);
    Lattice::Rgb edgeColor = Lattice::Rgb::hex(0x0d0f12);
    float edgeWidth = 1.5f;
    Lattice::Rgb hiddenColor = Lattice::Rgb::hex(0x73787f);
    float hiddenWidth = 1.0f;
    float dashLength = 8.0f;
    float creaseAngle = 30.0f;

    bool triangles = false;
    Lattice::Rgb triangleColor = Lattice::Rgb::hex(0x14171a);
    float triangleWidth = 1.0f;

    Mode mode() const {
        if (display == "shaded-edges") return Mode::ShadedEdges;
        if (display == "hidden-removed") return Mode::HiddenRemoved;
        if (display == "hidden-visible") return Mode::HiddenVisible;
        if (display == "wireframe") return Mode::Wireframe;
        return Mode::Shaded;
    }

    /// Blends over what is behind it, with a surface of `opacity`: drawn after the opaque objects.
    bool transparent(float opacity) const {
        const Mode m = mode();
        return m == Mode::Wireframe || ((m == Mode::Shaded || m == Mode::ShadedEdges) && opacity < 1.0f);
    }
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
