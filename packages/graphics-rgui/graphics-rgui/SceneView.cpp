#include "SceneView.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include <RmlUi/Core/Event.h>
#include <rgui/Dom.hpp>

namespace GraphicsRgui {

SceneView::SceneView(Wgpu::Device& device, Viewport& viewport, Rgui::ExternalTextureAPI& textures,
                     Lattice::Focus<InputTargetAPI> inputFocus)
    : viewport_(viewport), textures_(textures), inputFocus_(std::move(inputFocus)),
      render_(device, std::make_unique<TextureTarget>(device, viewport.scene().layout().colorFormat())),
      target_(static_cast<TextureTarget*>(&render_.target())) {
    render_.setViewports({&viewport_});
}

SceneView::~SceneView() { unmount(); }

std::filesystem::path SceneView::stylesheet() const {
    return Rgui::resolvePackageConfig("graphics-rgui", "graphics-rgui", GRAPHICS_RGUI_CONFIG, "scene.css");
}

void SceneView::focusController() {
    if (viewport_.scene().controller && inputFocus_.valid())
        inputFocus_.set(static_cast<InputTargetAPI*>(viewport_.scene().controller));
}

void SceneView::mount(Rml::Element& container, Rgui::PanelHost&) {
    unmount();
    container_ = &container;
    auto* rootEl = Rgui::mk(*container_, "div", "rgui-scene");
    if (!rootEl) return;
    imgEl_ = Rgui::mk(*rootEl, "img", "rgui-scene-img");
    auto* hud = Rgui::mk(*rootEl, "div", "rgui-scene-hud");
    hudCam_ = Rgui::mk(*hud, "span", "rgui-scene-cam", "Scene");
    hudFps_ = Rgui::mk(*hud, "span", "rgui-scene-fps");
    events_.on(rootEl, Rml::EventId::Mousemove, [this](Rml::Event& ev) {
        if (!imgEl_) return;
        const float x = ev.GetParameter<float>("mouse_x", 0.0f) - imgEl_->GetAbsoluteLeft();
        const float y = ev.GetParameter<float>("mouse_y", 0.0f) - imgEl_->GetAbsoluteTop();
        render_.cursor() = {x, y};
        focusController();
    });
    events_.on(rootEl, Rml::EventId::Mousedown, [this](Rml::Event&) { focusController(); });
}

void SceneView::unmount() {
    events_.clear();
    if (texHandle_ != 0) {
        textures_.unregisterTexture(texHandle_);
        texHandle_ = 0;
    }
    imgEl_ = hudCam_ = hudFps_ = nullptr;
    if (container_) {
        container_->SetInnerRML("");
        container_ = nullptr;
    }
}

void SceneView::update(float dt) {
    if (!container_ || !imgEl_ || !target_) return;
    const uint32_t w = uint32_t(std::clamp(int(std::lround(container_->GetClientWidth())), 0, 4096));
    const uint32_t h = uint32_t(std::clamp(int(std::lround(container_->GetClientHeight())), 0, 4096));
    if (w == 0 || h == 0) return;

    target_->resize({w, h});
    render_.frame(dt);
    if (auto* tex = target_->texture()) {
        if (texHandle_ == 0) {
            texHandle_ = textures_.registerTexture(tex->view(), w, h, Rgui::AlphaMode::Opaque);
            imgEl_->SetAttribute("src", "external://" + std::to_string(texHandle_));
        } else {
            textures_.updateTexture(texHandle_, tex->view(), w, h);
        }
    }

    fpsAccum_ += dt;
    ++fpsFrames_;
    if (hudFps_ && fpsAccum_ >= 0.5f) {
        hudFps_->SetInnerRML(std::format("{}x{} · {:.0f} fps", w, h, float(fpsFrames_) / fpsAccum_));
        fpsAccum_ = 0.0f;
        fpsFrames_ = 0;
    }
}

} // namespace GraphicsRgui
