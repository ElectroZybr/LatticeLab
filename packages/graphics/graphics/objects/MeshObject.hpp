#pragma once

#include <memory>

#include <graphics/GpuMesh.hpp>
#include <graphics/SceneObject.hpp>
#include <graphics/renderers/MeshRenderer.hpp>

/// A mesh drawn in a scene: its surface is the assigned material, its display `style`
/// (see MeshStyle), how it is drawn the assigned renderer; without one nothing is drawn.
class MeshObject final : public SceneObject {
public:
    explicit MeshObject(GpuMesh& mesh) : mesh_(mesh) {}

    /// The material is read at every render: its edits show at once.
    void setMaterial(const Material* material) { material_ = material; }
    void setRenderer(MeshRenderer* renderer);
    MeshRenderer* renderer() const noexcept { return renderer_; }

    void render(RenderPass& pass, const ViewState& view) override;
    bool transparent() const override { return style.transparent(material_ ? material_->opacity : 1.0f); }

    MeshStyle style;

private:
    GpuMesh& mesh_;
    const Material* material_ = nullptr;
    MeshRenderer* renderer_ = nullptr;
    std::unique_ptr<MeshRenderer::Binding> binding_;
};
