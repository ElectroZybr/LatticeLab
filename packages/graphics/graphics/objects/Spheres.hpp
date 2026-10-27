#pragma once

#include <memory>

#include <transfer/Input.hpp>

#include <graphics/SceneObject.hpp>
#include <graphics/renderers/SphereRenderer.hpp>

/// Spheres of published particles: centers, optional kinds and a palette, each a Dataset
/// on the GPU. The object knows data, not models, and not how spheres are drawn: the
/// renderer is assigned (setRenderer); without one nothing is drawn.
class Spheres final : public SceneObject {
public:
    Spheres(Transfer::Input& positions, Transfer::Input* kinds, Transfer::Input& palette)
        : data_{positions, kinds, palette} {}

    void setRenderer(SphereRenderer* renderer);
    SphereRenderer* renderer() const noexcept { return renderer_; }

    void render(RenderPass& pass, const ViewState& view) override;

    /// Spheres drawn by the last render.
    size_t count() const noexcept { return count_; }

private:
    SphereData data_;
    SphereRenderer* renderer_ = nullptr;
    std::unique_ptr<SphereRenderer::Binding> binding_;
    size_t count_ = 0;
};
