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

    glm::vec3 fillColor{0.95f, 0.95f, 0.96f};
    glm::vec3 edgeColor{0.05f, 0.06f, 0.07f};
    float edgeWidth = 1.5f;
    glm::vec3 hiddenColor{0.45f, 0.47f, 0.5f};
    float hiddenWidth = 1.0f;
    float dashLength = 8.0f;
    float creaseAngle = 30.0f;

    bool triangles = false;
    glm::vec3 triangleColor{0.08f, 0.09f, 0.1f};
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
