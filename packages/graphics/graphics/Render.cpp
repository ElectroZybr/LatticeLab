#include "Render.hpp"

#include <algorithm>
#include <optional>

#include <lattice-tools/Exception.hpp>

#include "RenderPass.hpp"

Render::Render(Wgpu::Device& device, std::unique_ptr<FrameTarget> target)
    : device_(device), target_(std::move(target)) {}

void Render::setViewports(std::vector<Viewport*> viewports) {
    for (Viewport* viewport : viewports)
        if (viewport->scene().layout().colorFormat() != target_->format())
            throw Lattice::Exception<Render>("a viewport's scene draws in another color format than the target");
    viewports_ = std::move(viewports);
    // Draw order is by layer; the stable sort keeps tree order within a layer.
    std::ranges::stable_sort(viewports_, {}, &Viewport::layer);
    if (std::ranges::find(viewports_, hovered_) == viewports_.end()) hovered_ = nullptr;
}

void Render::routeCursor(glm::uvec2 size) {
    for (Viewport* viewport : viewports_) viewport->place(size);
    Viewport* target = nullptr;
    for (auto it = viewports_.rbegin(); it != viewports_.rend() && !target; ++it)
        if ((*it)->contains(cursor_, size)) target = *it;
    for (Viewport* viewport : viewports_)
        viewport->hover(viewport == target ? std::optional{cursor_ - glm::vec2(viewport->position())} : std::nullopt);
    if (target != hovered_) {
        hovered_ = target;
        if (onHover_) onHover_(target);
    }
    // The controller follows the camera the viewport looks through, also when its focus changes.
    if (hovered_)
        if (auto* controller = hovered_->scene().controller) controller->attach(hovered_->camera(), hovered_);
}

void Render::frame(float) {
    const glm::uvec2 size = target_->size();
    routeCursor(size);
    for (Viewport* viewport : viewports_)
        if (auto* controller = viewport->scene().controller) controller->update();

    if (!size.x || !size.y) return;
    if (!depth_ || depth_->width() != size.x || depth_->height() != size.y)
        depth_ =
            std::make_unique<Wgpu::Texture>(device_, Wgpu::TextureDesc{.width = size.x,
                                                                       .height = size.y,
                                                                       .format = Wgpu::TextureFormat::Depth32Float,
                                                                       .usage = Wgpu::TextureUsage::RenderAttachment,
                                                                       .label = "render/depth"});
    const WGPUTextureView view = target_->acquire();
    if (!view) return;

    try {
        Wgpu::CommandList commands{device_};
        // The target shows the background of the scene drawn first (the lowest layer).
        const Lattice::Rgb background =
            viewports_.empty() ? Lattice::Rgb::hex(0x1b1b1f) : viewports_.front()->scene().background;
        RenderPass pass{commands, view, {background.r, background.g, background.b, 1.0f}, depth_.get()};
        for (Viewport* viewport : viewports_) viewport->render(pass, size);
        pass.end();
        std::vector<std::shared_ptr<ViewportCapture>> submittedTaps;
        if (auto* texTarget = dynamic_cast<TextureTarget*>(target_.get())) {
            if (Wgpu::Texture* texture = texTarget->texture()) {
                for (Viewport* viewport : viewports_) {
                    if (auto tap = viewport->capture()) {
                        if (tap->onFrame) tap->onFrame(commands, *texture);
                        if (tap->onSubmitted) submittedTaps.push_back(std::move(tap));
                    }
                }
            }
        }
        commands.submit();
        target_->present();
        for (const auto& tap : submittedTaps) tap->onSubmitted();
    } catch (...) {
        target_->release();
        throw;
    }
}
