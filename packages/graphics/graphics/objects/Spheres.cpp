#include "Spheres.hpp"

void Spheres::setRenderer(SphereRenderer* renderer) {
    if (renderer == renderer_) return;
    renderer_ = renderer;
    binding_.reset();
}

void Spheres::render(RenderPass& pass, const ViewState& view) {
    count_ = renderer_ ? renderer_->draw(pass, view, data_, binding_) : 0;
}
