#include "MeshObject.hpp"

void MeshObject::setRenderer(MeshRenderer* renderer) {
    if (renderer == renderer_) return;
    renderer_ = renderer;
    binding_.reset();
}

void MeshObject::render(RenderPass& pass, const ViewState& view) {
    if (renderer_) renderer_->draw(pass, view, mesh_, material_ ? *material_ : Material{}, style, model(), binding_);
}
