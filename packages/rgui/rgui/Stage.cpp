#include "Stage.hpp"

#include <cmath>
#include <format>

#include <RmlUi/Core.h>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

#include "InputMap.hpp"

namespace Rgui {
namespace {

Wgpu::SurfaceHandle toSurfaceHandle(const NativeWindow& native) {
    using Src = NativeWindow::Kind;
    using Dst = Wgpu::SurfaceHandle::Kind;
    Dst kind = Dst::None;
    switch (native.kind) {
    case Src::Win32: kind = Dst::Win32; break;
    case Src::X11: kind = Dst::X11; break;
    case Src::Wayland: kind = Dst::Wayland; break;
    case Src::Cocoa: kind = Dst::Cocoa; break;
    case Src::Metal: kind = Dst::Metal; break;
    default: break;
    }
    return {
        .kind = kind, .display = native.display, .window = native.window, .extra = native.extra, .owner = native.owner};
}

} // namespace

Stage::Stage(Wgpu::Device& device, WindowAPI& window, WgpuRenderer& renderer, RmlSession& session, std::string name)
    : contextName_("rgui:" + (name.empty() ? std::string("main") : std::move(name))), window_(window),
      surface_(device, toSurfaceHandle(window.native())), renderer_(renderer), session_(session) {
    const auto fb = window_.framebufferSize();
    width_ = fb.x > 0 ? static_cast<uint32_t>(fb.x) : 1280u;
    height_ = fb.y > 0 ? static_cast<uint32_t>(fb.y) : 720u;
    scale_ = window_.contentScale() > 0.0f ? window_.contentScale() : 1.0f;

    context_ = Rml::CreateContext(contextName_, Rml::Vector2i(static_cast<int>(width_), static_cast<int>(height_)));
    if (!context_) throw Lattice::Exception<Stage>("failed to create RmlUi context '{}'", contextName_);
    context_->SetDensityIndependentPixelRatio(scale_);

    const auto docFile = RmlSession::resolveAsset("window.rml");
    document_ = context_->LoadDocument(docFile.string());
    if (!document_) {
        Rml::RemoveContext(contextName_);
        context_ = nullptr;
        throw Lattice::Exception<Stage>("failed to load RML document '{}'", docFile.string());
    }
    headerEl_ = document_->GetElementById("rgui-header");
    contentEl_ = document_->GetElementById("rgui-content");
    paletteHash_ = paletteHash();
    attachStylesheet(*document_, RmlSession::resolveAsset("base.rcss"));
    document_->Show();
    window_.setTitle("LatticeLab");
    Lattice::Message::info("Rgui", "stage '{}' ready ({}x{}, scale {:.2f})", contextName_, width_, height_, scale_);
}

Stage::~Stage() {
    if (content_) {
        content_->unmount();
        content_ = nullptr;
    }
    headerEl_ = nullptr;
    contentEl_ = nullptr;
    if (document_) {
        document_->Close();
        document_ = nullptr;
    }
    if (context_) {
        Rml::RemoveContext(contextName_);
        context_ = nullptr;
    }
    session_.clearActiveWindow(&window_);
}

void Stage::setHeader(bool enabled) {
    header_ = enabled;
    if (headerEl_) headerEl_->SetClass("hidden", !header_);
}

void Stage::setContent(ViewAPI* view) {
    if (view == content_) return;
    if (content_) content_->unmount();
    content_ = view;
    if (!contentEl_) return;
    contentEl_->SetInnerRML("");
    if (!content_) return;
    attachStylesheet(*contentEl_, content_->stylesheet());
    content_->mount(*contentEl_);
    if (const auto t = content_->title(); !t.empty()) window_.setTitle(t);
}

bool Stage::wantsKeyboard() const {
    if (!context_) return false;
    const auto* focused = context_->GetFocusElement();
    if (!focused) return false;
    const auto& tag = focused->GetTagName();
    return tag == "input" || tag == "textarea";
}

void Stage::processEvents() {
    if (!context_) return;
    session_.setActiveWindow(&window_);

    const auto win = window_.windowSize();
    const auto fb = window_.framebufferSize();
    const float sx = win.x > 0.0f && fb.x > 0.0f ? fb.x / win.x : 1.0f;
    const float sy = win.y > 0.0f && fb.y > 0.0f ? fb.y / win.y : 1.0f;

    for (const auto& ev : window_.takeEvents()) {
        const int mods = toRmlMods(ev.mods);
        switch (ev.kind) {
        case WindowEvent::Kind::MouseMove:
            context_->ProcessMouseMove(static_cast<int>(std::lround(ev.x * sx)),
                                       static_cast<int>(std::lround(ev.y * sy)), mods);
            break;
        case WindowEvent::Kind::MouseLeave: context_->ProcessMouseLeave(); break;
        case WindowEvent::Kind::MouseButton:
            if (ev.pressed)
                context_->ProcessMouseButtonDown(ev.button, mods);
            else
                context_->ProcessMouseButtonUp(ev.button, mods);
            break;
        case WindowEvent::Kind::MouseWheel: context_->ProcessMouseWheel(Rml::Vector2f(-ev.x, -ev.y), mods); break;
        case WindowEvent::Kind::Key:
            if (const auto key = toRmlKey(ev.keyCode); key != Rml::Input::KI_UNKNOWN) {
                if (ev.pressed)
                    context_->ProcessKeyDown(key, mods);
                else
                    context_->ProcessKeyUp(key, mods);
            }
            break;
        case WindowEvent::Kind::Char:
            if (ev.codepoint >= 32) context_->ProcessTextInput(static_cast<Rml::Character>(ev.codepoint));
            break;
        case WindowEvent::Kind::Focus: break;
        }
    }
}

void Stage::render(float dt) {
    if (window_.shouldClose() || !context_) return;
    const auto fb = window_.framebufferSize();
    const uint32_t w = fb.x > 0 ? static_cast<uint32_t>(fb.x) : 0u;
    const uint32_t h = fb.y > 0 ? static_cast<uint32_t>(fb.y) : 0u;
    if (!w || !h) return;

    session_.setActiveWindow(&window_);
    if (const uint64_t nextHash = paletteHash(); nextHash != paletteHash_) {
        paletteHash_ = nextHash;
        if (document_) rebuildDocumentStyles(*document_);
    }
    if (content_) content_->update(dt);
    surface_.resize(w, h);
    if (w != width_ || h != height_) {
        width_ = w;
        height_ = h;
        context_->SetDimensions(Rml::Vector2i(static_cast<int>(width_), static_cast<int>(height_)));
    }
    if (const float scale = window_.contentScale(); scale > 0.0f && scale != scale_) {
        scale_ = scale;
        context_->SetDensityIndependentPixelRatio(scale_);
    }

    context_->Update();
    if (!surface_.acquire()) return;
    try {
        renderer_.renderFrame(surface_.view(), surface_.format(), width_, height_, *context_,
                              currentThemeTokens().clearColor);
        surface_.present();
    } catch (...) {
        surface_.releaseFrame();
        throw;
    }
}

} // namespace Rgui
