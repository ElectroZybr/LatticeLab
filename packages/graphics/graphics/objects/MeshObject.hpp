#pragma once

#include <memory>

#include <graphics/GpuMesh.hpp>
#include <graphics/SceneObject.hpp>
#include <graphics/renderers/MeshRenderer.hpp>

/// A mesh drawn in a scene. The look is `style` (see MeshStyle); how it is drawn is the
/// assigned renderer (setRenderer); without one nothing is drawn.
class MeshObject final : public SceneObject {
public:
    explicit MeshObject(GpuMesh& mesh) : mesh_(mesh) {}

    void setRenderer(MeshRenderer* renderer);
    MeshRenderer* renderer() const noexcept { return renderer_; }

    void render(RenderPass& pass, const ViewState& view) override;
    bool transparent() const override { return style.transparent(); }

    MeshStyle style;

private:
    GpuMesh& mesh_;
    MeshRenderer* renderer_ = nullptr;
    std::unique_ptr<MeshRenderer::Binding> binding_;
};
