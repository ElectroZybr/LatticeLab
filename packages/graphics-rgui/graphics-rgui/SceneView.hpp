#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

#include <Lattice/Composition.hpp>
#include <actions/InputTargetAPI.hpp>
#include <graphics/FrameTarget.hpp>
#include <graphics/Render.hpp>
#include <graphics/Viewport.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ExternalTextureAPI.hpp>
#include <rgui/ViewAPI.hpp>

namespace GraphicsRgui {

/// Zero-copy 3D WebGPU scene viewport panel for Rgui (mounts into Rgui-dock or any ViewAPI slot).
class SceneView final : public Rgui::ViewAPI {
public:
    SceneView(Wgpu::Device& device, Viewport& viewport, Rgui::ExternalTextureAPI& textures,
              Lattice::Focus<InputTargetAPI> inputFocus);
    ~SceneView() override;

    SceneView(const SceneView&) = delete;
    SceneView& operator=(const SceneView&) = delete;

    std::string_view title() const override { return "Scene"; }
    std::string_view icon() const override { return "scene"; }
    std::filesystem::path stylesheet() const override;

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;
    bool needsRedraw() const override { return container_ != nullptr; }

    uint64_t renderedFrames() const noexcept { return target_ ? target_->frame() : 0; }
    Rml::TextureHandle textureHandle() const noexcept { return texHandle_; }

private:
    void focusController();

    Viewport& viewport_;
    Rgui::ExternalTextureAPI& textures_;
    Lattice::Focus<InputTargetAPI> inputFocus_;
    Render render_;
    TextureTarget* target_ = nullptr;
    Rml::Element* container_ = nullptr;
    Rml::Element* imgEl_ = nullptr;
    Rml::Element* hudCam_ = nullptr;
    Rml::Element* hudFps_ = nullptr;
    Rgui::EventScope events_;
    Rml::TextureHandle texHandle_ = 0;
    float fpsAccum_ = 0.0f;
    int fpsFrames_ = 0;
};

} // namespace GraphicsRgui
