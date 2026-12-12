#include "Stage.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

#include <RmlUi/Core.h>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

#include "InputMap.hpp"
#include "Runtime.hpp"
#include "shell/Shell.hpp"

namespace Rgui {
namespace {

Wgpu::SurfaceHandle toSurfaceHandle(const NativeWindow& native) {
    using K = Wgpu::SurfaceHandle::Kind;
    static constexpr std::array map{K::None, K::Win32, K::X11, K::Wayland, K::Cocoa, K::Metal};
    const auto idx = size_t(native.kind);
    return {idx < map.size() ? map[idx] : K::None, native.display, native.window, native.extra, native.owner};
}

double msSince(FramePacer::Clock::time_point start) noexcept {
    return std::chrono::duration<double, std::milli>(FramePacer::Clock::now() - start).count();
}

CaptureRect parseCaptureRect(std::string_view text) {
    std::array<double, 4> v{};
    for (int i = 0; i < 4; ++i) {
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), v[i]);
        if (ec != std::errc{} || !std::isfinite(v[i])) throw Lattice::Exception<Stage>("invalid screenshot rect");
        text.remove_prefix(size_t(ptr - text.data()));
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        if (i < 3) {
            if (text.empty() || text.front() != ',') throw Lattice::Exception<Stage>("expected ',' in rect");
            text.remove_prefix(1);
        }
    }
    if (!text.empty() || v[2] <= 0.0 || v[3] <= 0.0) throw Lattice::Exception<Stage>("invalid screenshot rect");
    return {int(std::lround(v[0])), int(std::lround(v[1])), int(std::lround(v[2])), int(std::lround(v[3]))};
}

Rml::Element* resolveTarget(Rml::ElementDocument& doc, std::string_view target) {
    const std::string n(target);
    if (auto* el = doc.GetElementById(n)) return el;
    for (const auto& q : {"[data-panel='" + n + "']", "[data-name='" + n + "']", n})
        if (auto* el = doc.QuerySelector(q)) return el;
    return nullptr;
}

} // namespace

bool FramePacer::shouldRender(bool contentNeedsRedraw, uint64_t themeRev, uint64_t texRev, double rmlNextDelaySec,
                              Clock::time_point now) const noexcept {
    return dirty_ || contentNeedsRedraw || themeRev != lastThemeRev_ || texRev != lastTexRev_ ||
           (std::isfinite(rmlNextDelaySec) && rmlNextDelaySec <= 0.0) || (timerArmed_ && now >= nextTimer_);
}

void FramePacer::recordSkipped(double tickMs) noexcept {
    metrics_.tickMs = tickMs;
    ++metrics_.skippedFrames;
}

void FramePacer::recordRendered(double tickMs, double frameMs, uint64_t themeRev, uint64_t texRev,
                                double rmlNextDelaySec, Clock::time_point now) noexcept {
    dirty_ = (rmlNextDelaySec <= 0.0);
    timerArmed_ = !dirty_ && std::isfinite(rmlNextDelaySec);
    if (timerArmed_)
        nextTimer_ = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(rmlNextDelaySec));
    lastThemeRev_ = themeRev;
    lastTexRev_ = texRev;
    metrics_ = {tickMs, frameMs, std::max(metrics_.peakMs, frameMs), metrics_.renderedFrames + 1,
                metrics_.skippedFrames};
}

Stage::Stage(Wgpu::Device& device, WindowAPI& window, WgpuRenderer& renderer, RmlSession& session, std::string name,
             ThemeSync* theme, const uint64_t* textureRevision, Runtime* runtime)
    : contextName_("rgui:" + (name.empty() ? std::string("main") : std::move(name))), window_(window),
      surface_(device, toSurfaceHandle(window.native())), renderer_(renderer), session_(session), runtime_(runtime),
      theme_(theme), textureRevision_(textureRevision) {
    const auto fb = window_.framebufferSize();
    width_ = fb.x > 0 ? uint32_t(fb.x) : 1280u;
    height_ = fb.y > 0 ? uint32_t(fb.y) : 720u;
    scale_ = window_.contentScale() > 0.0f ? window_.contentScale() : 1.0f;
    if (!(context_ = Rml::CreateContext(contextName_, Rml::Vector2i(int(width_), int(height_)))))
        throw Lattice::Exception<Stage>("failed to create RmlUi context '{}'", contextName_);
    context_->SetDensityIndependentPixelRatio(scale_ * activeTheme().scaleFactor());
    const auto docFile = RmlSession::resolveConfig("window.html");
    if (!(document_ = context_->LoadDocument(docFile.string()))) {
        Rml::RemoveContext(contextName_);
        context_ = nullptr;
        throw Lattice::Exception<Stage>("failed to load RML document '{}'", docFile.string());
    }
    headerEl_ = document_->GetElementById("rgui-header");
    contentEl_ = document_->GetElementById("rgui-content");
    if (auto sheet = activeTheme().sharedStylesheet(activeTheme().buildSheetList(extraSheets_)))
        document_->SetStyleSheetContainer(std::move(sheet));
    appliedThemeRev_ = activeTheme().revision();
    document_->Show();
    window_.setTitle("LatticeLab");
    if (runtime_) runtime_->registerStage(this);
    Lattice::Message::info("Rgui", "stage '{}' ready ({}x{}, scale {:.2f})", contextName_, width_, height_, scale_);
}

Stage::~Stage() {
    if (runtime_) runtime_->unregisterStage(this);
    menu_.reset();
    if (content_) content_->unmount();
    content_ = nullptr;
    headerEl_ = contentEl_ = nullptr;
    if (document_) std::exchange(document_, nullptr)->Close();
    if (context_) {
        Rml::RemoveContext(contextName_);
        context_ = nullptr;
    }
    session_.clearActiveWindow(&window_);
}

void Stage::setHeader(bool enabled) {
    if (header_ == enabled) return;
    header_ = enabled;
    if (headerEl_) headerEl_->SetClass("hidden", !header_);
    pacer_.markDirty();
}
void Stage::setThemeSync(ThemeSync* theme, const uint64_t* textureRevision) {
    theme_ = theme;
    textureRevision_ = textureRevision;
    appliedThemeRev_ = 0;
    pacer_.markDirty();
}
void Stage::setShellServices(ShellServices services) {
    menu_ = std::make_unique<MenuRenderer>(std::move(services), *this);
}
void Stage::openContextMenu(glm::vec2 pos, Lattice::NodeId exportGroup) {
    if (!menu_ || !document_) return;
    attachStylesheet(RmlSession::resolveConfig("shell.css"));
    menu_->openContextMenu(*document_, pos, exportGroup);
    pacer_.markDirty();
}
void Stage::openContextMenu(glm::vec2 pos, std::span<const ContextMenuItem> items) {
    if (!menu_ || !document_) return;
    attachStylesheet(RmlSession::resolveConfig("shell.css"));
    menu_->openContextMenu(*document_, pos, items);
    pacer_.markDirty();
}
void Stage::attachStylesheet(const std::filesystem::path& file) {
    if (file.empty() || std::ranges::find(extraSheets_, file) != extraSheets_.end()) return;
    extraSheets_.push_back(file);
    appliedThemeRev_ = 0;
    pacer_.markDirty();
}
void Stage::setContent(ViewAPI* view) {
    if (view == content_) return;
    if (content_) content_->unmount();
    content_ = view;
    if (!contentEl_) return;
    contentEl_->SetInnerRML("");
    pacer_.markDirty();
    if (!content_) return;
    attachStylesheet(content_->stylesheet());
    content_->mount(*contentEl_, *this);
    if (const auto t = content_->title(); !t.empty()) window_.setTitle(t);
}
bool Stage::wantsKeyboard() const {
    const auto* f = context_ ? context_->GetFocusElement() : nullptr;
    return f && (f->GetTagName() == "input" || f->GetTagName() == "textarea");
}

InputCapture Stage::processEvents(std::span<const WindowEvent> events) {
    if (!context_) return {};
    session_.setActiveWindow(&window_);
    if (!events.empty()) pacer_.markDirty();
    const auto win = window_.windowSize(), fb = window_.framebufferSize();
    const float sx = win.x > 0.0f && fb.x > 0.0f ? fb.x / win.x : 1.0f;
    const float sy = win.y > 0.0f && fb.y > 0.0f ? fb.y / win.y : 1.0f;
    for (const auto& ev : events) {
        const int mods = toRmlMods(ev.mods);
        using K = WindowEvent::Kind;
        if (ev.kind == K::MouseMove)
            context_->ProcessMouseMove(int(std::lround(ev.x * sx)), int(std::lround(ev.y * sy)), mods);
        else if (ev.kind == K::MouseLeave)
            context_->ProcessMouseLeave();
        else if (ev.kind == K::MouseButton)
            ev.pressed ? context_->ProcessMouseButtonDown(ev.button, mods)
                       : context_->ProcessMouseButtonUp(ev.button, mods);
        else if (ev.kind == K::MouseWheel)
            context_->ProcessMouseWheel(Rml::Vector2f(-ev.x, -ev.y), mods);
        else if (ev.kind == K::Key) {
            if (const auto key = toRmlKey(ev.keyCode); key != Rml::Input::KI_UNKNOWN)
                ev.pressed ? context_->ProcessKeyDown(key, mods) : context_->ProcessKeyUp(key, mods);
        } else if (ev.kind == K::Char && ev.codepoint >= 32)
            context_->ProcessTextInput(static_cast<Rml::Character>(ev.codepoint));
    }
    return InputCapture{.keyboard = wantsKeyboard(), .pointer = false};
}

void Stage::frame(float dt) {
    if (window_.shouldClose() || !context_) return;
    const auto t0 = FramePacer::Clock::now();
    const auto fb = window_.framebufferSize();
    const uint32_t w = fb.x > 0 ? uint32_t(fb.x) : 0u, h = fb.y > 0 ? uint32_t(fb.y) : 0u;
    if (!w || !h) return;
    session_.setActiveWindow(&window_);
    auto& theme = activeTheme();
    theme.sync(session_);
    if (w != width_ || h != height_) {
        width_ = w;
        height_ = h;
        context_->SetDimensions(Rml::Vector2i(int(w), int(h)));
        pacer_.markDirty();
    }
    const float effScale = (window_.contentScale() > 0.0f ? window_.contentScale() : 1.0f) * theme.scaleFactor();
    if (effScale != scale_) {
        scale_ = effScale;
        context_->SetDensityIndependentPixelRatio(scale_);
        renderer_.setDpiScale(scale_);
        pacer_.markDirty();
    }
    if (appliedThemeRev_ != theme.revision() && document_) {
        if (auto sheet = theme.sharedStylesheet(theme.buildSheetList(extraSheets_)))
            document_->SetStyleSheetContainer(std::move(sheet));
        appliedThemeRev_ = theme.revision();
        pacer_.markDirty();
    }
    if (content_) content_->update(dt);
    const uint64_t texRev = textureRevision_ ? *textureRevision_ : 0u;
    if (!pacer_.shouldRender(content_ && content_->needsRedraw(), theme.revision(), texRev,
                             context_->GetNextUpdateDelay(), FramePacer::Clock::now())) {
        pacer_.recordSkipped(msSince(t0));
        return;
    }
    context_->Update();
    const double tickMs = msSince(t0);
    surface_.resize(w, h);
    if (!surface_.acquire()) {
        pacer_.recordSkipped(tickMs);
        return;
    }
    try {
        renderer_.renderFrame(surface_.view(), surface_.format(), width_, height_, *context_,
                              theme.tokens().clearColor);
        surface_.present();
        pacer_.recordRendered(tickMs, msSince(t0), theme.revision(), texRev, context_->GetNextUpdateDelay(),
                              FramePacer::Clock::now());
    } catch (...) {
        surface_.releaseFrame();
        throw;
    }
}

void Stage::screenshot(const std::filesystem::path& path, std::optional<std::string_view> target,
                       std::optional<std::string_view> rect) {
    if (!context_ || !document_) throw Lattice::Exception<Stage>("stage document is not ready");
    context_->Update();
    CaptureRect crop{0, 0, int(width_), int(height_)};
    if (target && !target->empty()) {
        auto* el = resolveTarget(*document_, *target);
        if (!el) throw Lattice::Exception<Stage>("screenshot target '{}' not found", *target);
        crop = {int(std::lround(el->GetAbsoluteLeft())), int(std::lround(el->GetAbsoluteTop())),
                std::max(1, int(std::lround(el->GetOffsetWidth()))),
                std::max(1, int(std::lround(el->GetOffsetHeight())))};
    }
    if (rect && !rect->empty()) {
        const auto r = parseCaptureRect(*rect);
        crop = target && !target->empty() ? CaptureRect{crop.x + r.x, crop.y + r.y, r.width, r.height} : r;
    }
    const int x0 = std::clamp(crop.x, 0, int(width_)), y0 = std::clamp(crop.y, 0, int(height_)),
              w = std::clamp(crop.x + crop.width, x0, int(width_)) - x0,
              h = std::clamp(crop.y + crop.height, y0, int(height_)) - y0;
    if (w <= 0 || h <= 0) throw Lattice::Exception<Stage>("screenshot crop rect is empty");
    renderer_.captureToFile(*context_, path, {x0, y0, w, h}, activeTheme().tokens().clearColor);
}

} // namespace Rgui
