#include "Stage.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

#include <RmlUi/Core.h>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Charconv.hpp>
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
        const auto [ptr, ec] = Lattice::fromChars(text.data(), text.data() + text.size(), v[i]);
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

std::optional<WindowEdge> hitTestResizeEdge(float x, float y, float w, float h) noexcept {
    constexpr float kEdge = 6.0f, kTopEdge = 4.0f, kCorner = 12.0f;
    if (w <= kCorner * 2.0f || h <= kCorner * 2.0f) return std::nullopt;
    const bool l = x >= 0.0f && x<kEdge, r = x> w - kEdge && x <= w;
    const bool t = y >= 0.0f && y<kTopEdge, b = y> h - kEdge && y <= h;
    if (!l && !r && !t && !b) return std::nullopt;
    const bool lc = x<kCorner, rc = x> w - kCorner, tc = y<kCorner, bc = y> h - kCorner;
    if ((l && tc) || (t && lc)) return WindowEdge::TopLeft;
    if ((r && tc) || (t && rc)) return WindowEdge::TopRight;
    if ((l && bc) || (b && lc)) return WindowEdge::BottomLeft;
    if ((r && bc) || (b && rc)) return WindowEdge::BottomRight;
    if (l) return WindowEdge::Left;
    if (r) return WindowEdge::Right;
    if (t) return WindowEdge::Top;
    return WindowEdge::Bottom;
}

WindowCursor edgeCursor(WindowEdge edge) noexcept {
    switch (edge) {
    case WindowEdge::Left:
    case WindowEdge::Right: return WindowCursor::ResizeEW;
    case WindowEdge::Top:
    case WindowEdge::Bottom: return WindowCursor::ResizeNS;
    case WindowEdge::TopLeft:
    case WindowEdge::BottomRight: return WindowCursor::ResizeNWSE;
    case WindowEdge::TopRight:
    case WindowEdge::BottomLeft: return WindowCursor::ResizeNESW;
    }
    return WindowCursor::Arrow;
}

WindowHit edgeToHit(WindowEdge edge) noexcept {
    switch (edge) {
    case WindowEdge::Left: return WindowHit::ResizeLeft;
    case WindowEdge::Right: return WindowHit::ResizeRight;
    case WindowEdge::Top: return WindowHit::ResizeTop;
    case WindowEdge::Bottom: return WindowHit::ResizeBottom;
    case WindowEdge::TopLeft: return WindowHit::ResizeTopLeft;
    case WindowEdge::TopRight: return WindowHit::ResizeTopRight;
    case WindowEdge::BottomLeft: return WindowHit::ResizeBottomLeft;
    case WindowEdge::BottomRight: return WindowHit::ResizeBottomRight;
    }
    return WindowHit::Normal;
}

bool rectContains(Rml::Element& el, float x, float y) noexcept {
    const float l = el.GetAbsoluteLeft(), t = el.GetAbsoluteTop();
    return x >= l && x < l + el.GetOffsetWidth() && y >= t && y < t + el.GetOffsetHeight();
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
    const auto windowScale = window_.contentScale();
    scale_ = (windowScale > 0.0f ? windowScale : 1.0f) * activeTheme().scaleFactor();
    renderer_.setDpiScale(scale_);
    if (!(context_ = Rml::CreateContext(contextName_, Rml::Vector2i(int(width_), int(height_)))))
        throw Lattice::Exception<Stage>("failed to create RmlUi context '{}'", contextName_);
    context_->SetDensityIndependentPixelRatio(scale_);
    const auto docFile = RmlSession::resolveConfig("window.html");
    if (!(document_ = context_->LoadDocument(docFile.string()))) {
        Rml::RemoveContext(contextName_);
        context_ = nullptr;
        throw Lattice::Exception<Stage>("failed to load RML document '{}'", docFile.string());
    }
    headerEl_ = document_->GetElementById("rgui-header");
    contentEl_ = document_->GetElementById("rgui-content");
    extraSheets_.push_back(RmlSession::resolveConfig("shell.css"));
    if (auto sheet = activeTheme().sharedStylesheet(activeTheme().buildSheetList(extraSheets_)))
        document_->SetStyleSheetContainer(std::move(sheet));
    appliedThemeRev_ = activeTheme().revision();
    document_->Show();
    window_.setTitle("LatticeLab");
    window_.setHitTest([this](glm::vec2 pt) { return hitTest(pt); });
    if (runtime_) runtime_->registerStage(this);
    Lattice::Message::info("Rgui", "stage '{}' ready ({}x{}, scale {:.2f})", contextName_, width_, height_, scale_);
}

Stage::~Stage() {
    window_.setHitTest({});
    if (runtime_) runtime_->unregisterStage(this);
    headerEvents_.clear();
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
void Stage::setBar(Lattice::NodeId barGroup) {
    barGroup_ = barGroup;
    appliedLocaleRev_ = runtime_ ? runtime_->locales().revision() : 0;
    headerEvents_.clear();
    if (!headerEl_ || !menu_) return;
    if (barGroup_ == Lattice::InvalidNodeId) {
        menu_->unmount();
        return;
    }
    menu_->mountBar(*headerEl_, barGroup_);
    headerEvents_.on(headerEl_, Rml::EventId::Mousedown, [this](Rml::Event& ev) {
        if (window_.decorated() || window_.supportsHitTest() || ev.GetParameter<int>("button", 0) != 0) return;
        auto* tgt = ev.GetTargetElement();
        if (tgt && (tgt == headerEl_ || tgt->IsClassSet("rgui-bar-zone"))) window_.startSystemMove();
    });
    headerEvents_.on(headerEl_, Rml::EventId::Dblclick, [this](Rml::Event& ev) {
        if (window_.decorated()) return;
        auto* tgt = ev.GetTargetElement();
        if (tgt && (tgt == headerEl_ || tgt->IsClassSet("rgui-bar-zone"))) window_.setMaximized(!window_.maximized());
    });
    pacer_.markDirty();
}
void Stage::setShellServices(ShellServices services) {
    tree_ = services.tree;
    menu_ = std::make_unique<MenuRenderer>(std::move(services), *this);
}
void Stage::syncBar(Lattice::NodeId ownerId) {
    Lattice::NodeId barId = Lattice::InvalidNodeId;
    if (tree_)
        for (auto ch : tree_.children(ownerId))
            if (tree_.info(ch).name == "bar") {
                barId = ch;
                break;
            }
    setBar(barId);
}
void Stage::openContextMenu(glm::vec2 pos, Lattice::NodeId exportGroup) {
    if (!menu_ || !document_) return;
    menu_->openContextMenu(*document_, pos, exportGroup);
    pacer_.markDirty();
}
void Stage::openContextMenu(glm::vec2 pos, std::span<const ContextMenuItem> items) {
    if (!menu_ || !document_) return;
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
    if (menu_) menu_->closePopups();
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

WindowHit Stage::hitTest(glm::vec2 pt) const {
    if (window_.decorated()) return WindowHit::Normal;
    const auto win = window_.windowSize(), fb = window_.framebufferSize();
    if (win.x <= 0.0f || win.y <= 0.0f) return WindowHit::Normal;
    if (!window_.maximized() && !window_.fullscreen())
        if (auto edge = hitTestResizeEdge(pt.x, pt.y, win.x, win.y)) return edgeToHit(*edge);
    if (!header_ || !headerEl_ || (menu_ && menu_->isOpen())) return WindowHit::Normal;
    const float rx = pt.x * (fb.x > 0.0f ? fb.x / win.x : 1.0f);
    const float ry = pt.y * (fb.y > 0.0f ? fb.y / win.y : 1.0f);
    if (!rectContains(*headerEl_, rx, ry)) return WindowHit::Normal;
    for (int i = 0; i < headerEl_->GetNumChildren(); ++i) {
        auto* zone = headerEl_->GetChild(i);
        if (!zone) continue;
        for (int j = 0; j < zone->GetNumChildren(); ++j)
            if (auto* item = zone->GetChild(j); item && rectContains(*item, rx, ry)) return WindowHit::Normal;
    }
    return WindowHit::Draggable;
}

InputCapture Stage::processEvents(std::span<const WindowEvent> events) {
    if (!context_) return {};
    session_.setActiveWindow(&window_);
    if (!events.empty()) pacer_.markDirty();
    const auto win = window_.windowSize(), fb = window_.framebufferSize();
    const float sx = win.x > 0.0f && fb.x > 0.0f ? fb.x / win.x : 1.0f;
    const float sy = win.y > 0.0f && fb.y > 0.0f ? fb.y / win.y : 1.0f;
    const bool framelessResize = !window_.decorated() && !window_.supportsHitTest() && header_ &&
                                 !window_.maximized() && !window_.fullscreen() && win.x > 0.0f && win.y > 0.0f;
    bool pointerCaptured = false;
    for (const auto& ev : events) {
        const int mods = toRmlMods(ev.mods);
        using K = WindowEvent::Kind;
        if (ev.kind == K::MouseMove) {
            lastCursor_ = {ev.x, ev.y};
            if (framelessResize) {
                if (auto edge = hitTestResizeEdge(ev.x, ev.y, win.x, win.y)) {
                    window_.setCursor(edgeCursor(*edge));
                    resizeCursorActive_ = true;
                } else if (resizeCursorActive_) {
                    window_.setCursor(WindowCursor::Arrow);
                    resizeCursorActive_ = false;
                }
            }
            context_->ProcessMouseMove(int(std::lround(ev.x * sx)), int(std::lround(ev.y * sy)), mods);
        } else if (ev.kind == K::MouseLeave) {
            if (resizeCursorActive_) {
                window_.setCursor(WindowCursor::Arrow);
                resizeCursorActive_ = false;
            }
            context_->ProcessMouseLeave();
        } else if (ev.kind == K::MouseButton) {
            if (framelessResize && ev.button == 0 && ev.pressed) {
                if (auto edge = hitTestResizeEdge(lastCursor_.x, lastCursor_.y, win.x, win.y)) {
                    window_.startSystemResize(*edge);
                    pointerCaptured = true;
                    continue;
                }
            }
            ev.pressed ? context_->ProcessMouseButtonDown(ev.button, mods)
                       : context_->ProcessMouseButtonUp(ev.button, mods);
        } else if (ev.kind == K::MouseWheel)
            context_->ProcessMouseWheel(Rml::Vector2f(-ev.x, -ev.y), mods);
        else if (ev.kind == K::Key) {
            if (const auto key = toRmlKey(ev.keyCode); key != Rml::Input::KI_UNKNOWN)
                ev.pressed ? context_->ProcessKeyDown(key, mods) : context_->ProcessKeyUp(key, mods);
        } else if (ev.kind == K::Char && ev.codepoint >= 32)
            context_->ProcessTextInput(static_cast<Rml::Character>(ev.codepoint));
    }
    return InputCapture{.keyboard = wantsKeyboard(), .pointer = pointerCaptured};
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
        pacer_.markDirty();
    }
    if (appliedThemeRev_ != theme.revision() && document_) {
        if (auto sheet = theme.sharedStylesheet(theme.buildSheetList(extraSheets_)))
            document_->SetStyleSheetContainer(std::move(sheet));
        appliedThemeRev_ = theme.revision();
        pacer_.markDirty();
    }
    if (runtime_ && barGroup_ != Lattice::InvalidNodeId && appliedLocaleRev_ != runtime_->locales().revision())
        setBar(barGroup_);
    const bool frameless = !window_.decorated() && !window_.maximized() && !window_.fullscreen();
    if (frameless != frameless_) {
        frameless_ = frameless;
        if (document_) document_->SetClass("rgui-frameless", frameless_);
        pacer_.markDirty();
    }
    if (content_) content_->update(dt);
    if (menu_ && menu_->sync(window_.maximized())) pacer_.markDirty();
    const uint64_t texRev = textureRevision_ ? *textureRevision_ : 0u;
    if (!pacer_.shouldRender(content_ && content_->needsRedraw(), theme.revision(), texRev,
                             context_->GetNextUpdateDelay(), FramePacer::Clock::now())) {
        pacer_.recordSkipped(msSince(t0));
        return;
    }
    renderer_.setDpiScale(scale_);
    context_->Update();
    const double tickMs = msSince(t0);
    surface_.resize(w, h);
    if (!surface_.acquire()) {
        pacer_.recordSkipped(tickMs);
        return;
    }
    try {
        const auto clearColor = frameless_ ? std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f} : theme.tokens().clearColor;
        renderer_.renderFrame(surface_.view(), surface_.format(), width_, height_, *context_, clearColor);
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
    const bool frameless = !window_.decorated() && !window_.maximized() && !window_.fullscreen();
    if (frameless != frameless_) {
        frameless_ = frameless;
        document_->SetClass("rgui-frameless", frameless_);
    }
    if (content_) content_->update(0.0f);
    renderer_.setDpiScale(scale_);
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
    const auto clearColor =
        frameless_ ? std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f} : activeTheme().tokens().clearColor;
    renderer_.captureToFile(*context_, path, {x0, y0, w, h}, clearColor);
}

} // namespace Rgui
