#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <rgui/ExternalTextureAPI.hpp>
#include <rgui/shell/Shell.hpp>
#include <wgpu/Device.hpp>

#include "RmlRuntime.hpp"
#include "ThemeStyle.hpp"
#include "WgpuRenderer.hpp"

namespace Rgui {

class Stage;

/// Shared non-host UI runtime owned by the Rgui root node: WgpuRenderer, RmlSession, ThemeSync, catalogs, and
/// ExternalTextureAPI.
class Runtime final : public ExternalTextureAPI {
public:
    explicit Runtime(Wgpu::Device& device, Lattice::DocumentIO* io = nullptr)
        : renderer_(device), session_(&renderer_), locales_(io) {
        locale = locales_.current();
        renderer_.setIconResolver([this](std::string_view name) -> std::optional<std::string> {
            auto src = icons_.sourceFor(name);
            return src.empty() ? std::nullopt : std::optional{std::move(src)};
        });
    }

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    WgpuRenderer& renderer() noexcept { return renderer_; }
    RmlSession& session() noexcept { return session_; }
    ThemeSync& theme() noexcept { return theme_; }
    IconCatalog& icons() noexcept { return icons_; }
    const IconCatalog& icons() const noexcept { return icons_; }
    LocaleCatalog& locales() noexcept { return locales_; }
    const LocaleCatalog& locales() const noexcept { return locales_; }
    const uint64_t& textureRevision() const noexcept { return textureRevision_; }
    void setIconResolver(WgpuRenderer::IconResolver resolver) { renderer_.setIconResolver(std::move(resolver)); }

    void registerStage(Stage* stage) {
        if (stage && std::ranges::find(stages_, stage) == stages_.end()) stages_.push_back(stage);
    }
    void unregisterStage(Stage* stage) { std::erase(stages_, stage); }
    Stage* primaryStage() const noexcept { return stages_.empty() ? nullptr : stages_.front(); }

    std::string selected;
    std::string locale;

    Rml::TextureHandle registerTexture(WGPUTextureView view, uint32_t width, uint32_t height,
                                       AlphaMode alpha = AlphaMode::Opaque) override {
        const auto h = renderer_.registerExternalTexture(view, width, height, alpha);
        if (h) ++textureRevision_;
        return h;
    }

    void updateTexture(Rml::TextureHandle handle, WGPUTextureView view, uint32_t width, uint32_t height) override {
        renderer_.updateExternalTexture(handle, view, width, height);
        ++textureRevision_;
    }

    void unregisterTexture(Rml::TextureHandle handle) override {
        renderer_.unregisterExternalTexture(handle);
        ++textureRevision_;
    }

private:
    WgpuRenderer renderer_;
    RmlSession session_;
    ThemeSync theme_;
    IconCatalog icons_;
    LocaleCatalog locales_;
    std::vector<Stage*> stages_;
    uint64_t textureRevision_ = 0;
};

} // namespace Rgui
