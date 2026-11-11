#include "Render.hpp"

#include <algorithm>
#include <optional>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TextTheme.hpp>

#include "RenderPass.hpp"

namespace {
// The background of scenes, a color of the shared palette: it follows the interface's `bg` (`scene = &bg`) until it
// is given its own, so palettes change both.
const auto SceneStyle = Lattice::TextTheme::system().define("scene", "bg");

Color background() {
    const auto& style = Lattice::TextTheme::system().style(SceneStyle);
    const uint32_t color = style.color.kind == Lattice::TextColor::Kind::Rgb ? style.color.value : 0x1b1b1f;
    return {((color >> 16) & 0xff) / 255.0f, ((color >> 8) & 0xff) / 255.0f, (color & 0xff) / 255.0f, 1.0f};
}
}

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
        RenderPass pass{commands, view, background(), depth_.get()};
        for (Viewport* viewport : viewports_) viewport->render(pass, size);
        pass.end();
        commands.submit();
        target_->present();
    } catch (...) {
        target_->release();
        throw;
    }
}
