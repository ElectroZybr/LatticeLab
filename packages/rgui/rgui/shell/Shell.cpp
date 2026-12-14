#include "Shell.hpp"
#include <algorithm>
#include <format>
#include <unordered_set>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>
#include <lattice-tools/TableAPI.hpp>
#include <rgui/Dom.hpp>
#include <rgui/ThemeStyle.hpp>
#include <window-manager/platform/ModKey.hpp>

namespace Rgui {
namespace fs = std::filesystem;
using namespace Lattice;
using El = Rml::Element;
using Doc = Rml::ElementDocument;
using Ev = Rml::Event;
using EId = Rml::EventId;
namespace {
struct EvL final : Rml::EventListener {
    Rml::ObserverPtr<El> el;
    EId id{};
    bool cap{}, stop{};
    std::function<void(Ev&)> fn;
    EvL(El& e, EId i, std::function<void(Ev&)> f, bool c, bool s)
        : el(e.GetObserverPtr()), id(i), cap(c), stop(s), fn(std::move(f)) {
        e.AddEventListener(id, this, cap);
    }
    ~EvL() override {
        if (el) el->RemoveEventListener(id, this, cap);
    }
    void ProcessEvent(Ev& ev) override {
        if (stop) ev.StopPropagation();
        if (auto f = fn) f(ev);
    }
};
void on(ListenerBag& b, El* e, EId ev, std::function<void(Ev&)> f, bool c = false, bool s = false) {
    if (e) b.push_back(std::make_unique<EvL>(*e, ev, std::move(f), c, s));
}
std::string trMenu(const LocaleCatalog* loc, std::string_view key) {
    if (loc) {
        const std::string k(key);
        for (const std::string& cand : {k, "rgui.shell.menu." + k, "rgui.shell.window." + k, "titlebar." + k})
            if (auto r = loc->tr(cand, ""); !r.empty() && r != cand) return r;
    }
    std::string out(key);
    if (!out.empty()) out[0] = char(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}
constexpr std::string_view kIcons =
    "close:<path d='M18 6 6 18'/><path d='m6 6 12 12'/>|"
    "minimize:<path d='M5 12h14'/>|"
    "maximize:<rect x='5' y='5' width='14' height='14' rx='1.5'/>|"
    "restore:<rect x='7' y='5' width='12' height='12' rx='1.5'/><path d='M5 9v8.5A1.5 1.5 0 0 0 6.5 19H15'/>|"
    "menu:<path d='M4 12h16'/><path d='M4 6h16'/><path d='M4 18h16'/>|"
    "new_window:<rect x='3' y='3' width='18' height='18' rx='2'/><path d='M8 12h8'/><path d='M12 8v8'/>|"
    "chevron-left:<path d='m15 18-6-6 6-6'/>|"
    "chevron-right:<path d='m9 18 6-6-6-6'/>|"
    "chevron-down:<path d='m6 9 6 6 6-6'/>|"
    "check:<path d='M20 6 9 17l-5-5'/>|"
    "minus:<path d='M5 12h14'/>|"
    "plus:<path d='M5 12h14'/><path d='M12 5v14'/>|"
    "folder:<path d='M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 "
    "0-2 2v13a2 2 0 0 0 2 2Z'/>|"
    "file:<path d='M15 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7Z'/><path d='M14 2v4a2 2 0 0 0 2 2h4'/>|"
    "search:<path d='m21 21-4.34-4.34'/><circle cx='11' cy='11' r='8'/>|"
    "settings:<circle cx='12' cy='12' r='3'/><path d='M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 0 1-2.83 "
    "2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 0 1-4 0v-.09A1.65 1.65 0 0 0 9 19.4a1.65 "
    "1.65 0 0 0-1.82.33l-.06.06a2 2 0 0 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 0 "
    "1 0-4h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 0 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 "
    "1.82.33H9a1.65 1.65 0 0 0 1-1.51V3a2 2 0 0 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 "
    "0 0 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82V9a1.65 1.65 0 0 0 1.51 1H21a2 2 0 0 1 0 4h-.09a1.65 1.65 0 0 "
    "0-1.51 1z'/>|"
    "undo:<path d='M9 14 4 9l5-5'/><path d='M4 9h10.5a5.5 5.5 0 0 1 5.5 5.5a5.5 5.5 0 0 1-5.5 5.5H11'/>|"
    "redo:<path d='m15 14 5-5-5-5'/><path d='M20 9H9.5A5.5 5.5 0 0 0 4 14.5A5.5 5.5 0 0 0 9.5 20H13'/>|"
    "revert:<path d='M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8'/><path d='M3 3v5h5'/>|"
    "reset:<path d='M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8'/><path d='M3 3v5h5'/>|"
    "unlink:<path d='M15 7h2a5 5 0 0 1 0 10h-2m-6 0H7A5 5 0 0 1 7 7h2'/>|"
    "pin:<path d='M12 17v5'/><path d='M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 "
    "0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 "
    "0 1 1 1z'/>|"
    "save:<path d='M15.2 3a2 2 0 0 1 1.4.6l3.8 3.8a2 2 0 0 1 .6 1.4V19a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 "
    "2-2z'/><path d='M17 21v-7a1 1 0 0 0-1-1H8a1 1 0 0 0-1 1v7'/><path d='M7 3v4a1 1 0 0 0 1 1h7'/>|"
    "tree:<path d='M20 10a1 1 0 0 0 1-1V6a1 1 0 0 0-1-1h-2.5a1 1 0 0 1-.8-.4l-.9-1.2A1 1 0 0 0 15 3h-2a1 1 0 0 0-1 "
    "1v5a1 1 0 0 0 1 1Z'/><path d='M20 21a1 1 0 0 0 1-1v-3a1 1 0 0 0-1-1h-2.9a1 1 0 0 1-.88-.55l-.42-.85a1 1 0 0 "
    "0-.92-.6H13a1 1 0 0 0-1 1v5a1 1 0 0 0 1 1Z'/><path d='M3 5a2 2 0 0 0 2 2h3'/><path d='M3 3v13a2 2 0 0 0 2 2h3'/>|"
    "sliders:<path d='M10 5H3'/><path d='M12 19H3'/><path d='M14 3v4'/><path d='M16 17v4'/><path d='M21 12h-9'/><path "
    "d='M21 19h-5'/><path d='M21 5h-7'/><path d='M8 10v4'/><path d='M8 12H3'/>|"
    "package:<path d='M11 21.73a2 2 0 0 0 2 0l7-4A2 2 0 0 0 21 16V8a2 2 0 0 0-1-1.73l-7-4a2 2 0 0 0-2 0l-7 4A2 2 0 0 0 "
    "3 8v8a2 2 0 0 0 1 1.73z'/><path d='M12 22V12'/><polyline points='3.29 7 12 12 20.71 7'/><path d='m7.5 4.27 9 "
    "5.15'/>|"
    "scene:<path d='M21 8a2 2 0 0 0-1-1.73l-7-4a2 2 0 0 0-2 0l-7 4A2 2 0 0 0 3 8v8a2 2 0 0 0 1 1.73l7 4a2 2 0 0 0 2 "
    "0l7-4A2 2 0 0 0 21 16Z'/><path d='m3.3 7 8.7 5 8.7-5'/><path d='M12 22V12'/>|"
    "journal:<path d='M15 12h-5'/><path d='M15 8h-5'/><path d='M19 17V5a2 2 0 0 0-2-2H4'/><path d='M8 21h12a2 2 0 0 0 "
    "2-2v-1a1 1 0 0 0-1-1H11a1 1 0 0 0-1 1v1a2 2 0 1 1-4 0V5a2 2 0 1 0-4 0v2a1 1 0 0 0 1 1h3'/>";
void flatObj(const Object& o, const std::string& p, std::unordered_map<std::string, std::string>& m) {
    for (const auto& [k, v] : o)
        v.is<ObjectPtr>()
            ? flatObj(*v.get<ObjectPtr>(), p.empty() ? k : p + "." + k, m)
            : void(m[p.empty() ? k : p + "." + k] = v.is<std::string>() ? v.get<std::string>() : v.toString());
}
std::string fmtKey(std::string s) {
    const char* m = WindowManager::Platform::PrimaryModifierIsSuper ? "Cmd+" : "Ctrl+";
    for (auto [f, t] : {std::pair{"Mod+", m}, {"Key", ""}, {"Digit", ""}})
        for (size_t p = 0; (p = s.find(f, p)) != std::string::npos;) s.replace(p, std::string_view(f).size(), t);
    return s;
}
void bumpNum(ExportsView& ex, ExportId id, const ParamRules& rules, const Rml::ObserverPtr<El>& txt, double dir) {
    auto v = ex.value(id);
    if (!v || (!v->is<int64_t>() && !v->is<double>())) return;
    bool isI = v->is<int64_t>();
    double c = isI ? double(v->get<int64_t>()) : v->get<double>(),
           s = isI ? 1.0 : ((rules.min && rules.max) ? (*rules.max - *rules.min) * .05 : .1);
    double n = std::clamp(c + dir * s, rules.min.value_or(-1e30), rules.max.value_or(1e30));
    Value nv = isI ? Value{int64_t(n + (n >= 0 ? .5 : -.5))} : Value{n};
    if (!ex.set(ex.resolveExport(id), nv).ok() || !txt) return;
    if (auto* ch = txt->GetFirstChild()) txt->RemoveChild(ch);
    if (auto* doc = txt->GetOwnerDocument())
        txt->AppendChild(doc->CreateTextNode((v = ex.value(id)) ? v->toString() : nv.toString()));
}
} // namespace
std::vector<ConfigRoot> layeredConfigRoots(std::string_view sub) {
    std::vector<ConfigRoot> out;
    std::error_code ec;
    const auto cwd = fs::current_path(ec);
    const fs::path srcPkgs = fs::path(RGUI_CONFIG).parent_path().parent_path().parent_path();
    const bool hasCwdPkgs = fs::is_directory(cwd / "packages", ec);
    const fs::path pkgsRoot = hasCwdPkgs ? (cwd / "packages") : srcPkgs;
    std::vector<fs::path> pkgs;
    for (const auto& e : fs::directory_iterator(pkgsRoot, ec))
        if (e.is_directory(ec) && fs::is_directory(e.path() / "config" / sub, ec)) pkgs.push_back(e.path());
    std::ranges::sort(pkgs);
    for (const auto& p : pkgs) out.push_back({p / "config" / sub, p.filename().string()});
    if (!hasCwdPkgs && fs::is_directory(srcPkgs.parent_path() / "config" / sub, ec))
        out.push_back({srcPkgs.parent_path() / "config" / sub, {}});
    for (const auto& r : {cwd / "config" / sub, cwd / "user" / "config" / sub})
        if (fs::is_directory(r, ec)) out.push_back({r, {}});
    return out;
}
void IconCatalog::reload() {
    icons_.clear();
    for (size_t i = 0; i < kIcons.size();) {
        size_t c = kIcons.find(':', i), b = kIcons.find('|', i), e = b == std::string_view::npos ? kIcons.size() : b;
        auto svg = std::format("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' "
                               "stroke='currentColor' stroke-width='2' stroke-linecap='round' "
                               "stroke-linejoin='round'>{}</svg>",
                               kIcons.substr(c + 1, e - c - 1));
        icons_[std::string(kIcons.substr(i, c - i))] = {false, {}, std::move(svg)};
        i = e + 1;
    }
    auto roots = roots_;
    if (roots.empty())
        for (const auto& r : layeredConfigRoots("rgui/icons")) roots.push_back(r.folder);
    std::error_code ec;
    for (const auto& rt : roots)
        for (const auto& e : fs::recursive_directory_iterator(rt, ec)) {
            if (!e.is_regular_file(ec)) continue;
            auto rel = fs::relative(e.path(), rt, ec).generic_string(), ext = e.path().extension().string();
            bool cs = rel.ends_with(".color.svg"),
                 ras = ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga";
            if (cs || ext == ".svg" || ras)
                icons_[rel.substr(0, rel.size() - (cs ? 10 : ext.size()))] = {cs || ras, e.path(), {}};
        }
    ++rev_;
}
std::optional<IconEntry> IconCatalog::find(std::string_view n) const {
    auto i = icons_.find(std::string(n));
    return i == icons_.end() ? std::nullopt : std::optional{i->second};
}
std::string IconCatalog::sourceFor(std::string_view n) const {
    auto e = find(n);
    return !e ? "" : (!e->file.empty() ? e->file.generic_string() : "svg:" + e->svg);
}
LocaleCatalog::LocaleCatalog(DocumentIO* io, std::string fb, std::vector<ConfigRoot> r)
    : io_(io), fb_(std::move(fb)), cur_(fb_), roots_(std::move(r)) {
    reload();
}
std::vector<std::string> LocaleCatalog::choices() const {
    std::vector<std::string> o;
    for (auto& [k, _] : locs_) o.push_back(k);
    return std::ranges::sort(o), o;
}
ParamResult LocaleCatalog::select(std::string_view c) {
    return locs_.contains(std::string(c)) ? (cur_ = c, ++rev_, ParamResult{})
                                          : reject(ParamError::Choice, "unknown locale");
}
void LocaleCatalog::reload() {
    locs_.clear();
    if (!io_) return void(++rev_);
    std::error_code ec;
    auto load = [&](const fs::path& f, const std::string& code, const std::string& pfx) {
        const auto doc = io_->read(f);
        auto& [fb, msgs] = locs_[code];
        if (auto* mt = doc.get("meta"); mt && mt->is<ObjectPtr>())
            if (auto& m = *mt->get<ObjectPtr>(); m.contains("fallback") && m.at("fallback").is<std::string>())
                fb = m.at("fallback").get<std::string>();
        if (auto* ms = doc.get("messages"); ms && ms->is<ObjectPtr>()) flatObj(*ms->get<ObjectPtr>(), pfx, msgs);
    };
    auto scan = [&](const fs::path& dir, const std::string& pkg) {
        for (const auto& f : fs::recursive_directory_iterator(dir, ec)) {
            if (!f.is_regular_file(ec) || !io_->supports(f.path())) continue;
            auto rel = fs::relative(f.path(), dir, ec).replace_extension().generic_string();
            std::ranges::replace(rel, '/', '.');
            load(f.path(), dir.filename().string(), rel == "meta" ? "" : (pkg.empty() ? rel : pkg + "." + rel));
        }
    };
    for (const auto& r : roots_.empty() ? layeredConfigRoots("locales") : roots_)
        for (const auto& e : fs::directory_iterator(r.folder, ec)) {
            if (e.is_regular_file(ec) && io_->supports(e.path())) load(e.path(), e.path().stem().string(), {});
            if (e.is_directory(ec)) scan(e.path(), r.package);
        }
    ++rev_;
}
std::string LocaleCatalog::tr(std::string_view key, std::string_view fb) const {
    std::unordered_set<std::string> seen;
    for (std::string c = cur_; !c.empty() && seen.insert(c).second;) {
        auto it = locs_.find(c);
        if (it == locs_.end()) break;
        if (auto m = it->second.second.find(std::string(key)); m != it->second.second.end()) return m->second;
        c = it->second.first;
    }
    if (auto it = locs_.find(fb_); it != locs_.end() && !seen.contains(fb_))
        if (auto m = it->second.second.find(std::string(key)); m != it->second.second.end()) return m->second;
    return fb.empty() ? std::string(key) : std::string(fb);
}
El* ensureOverlay(Doc& doc) {
    if (auto* ov = doc.GetElementById("rgui-overlay")) return ov;
    auto* ov = Rgui::mk(doc, "div", "rgui-overlay");
    return ov->SetId("rgui-overlay"), ov;
}
glm::vec2 clampToViewport(El& el, float x, float y, float m) {
    el.SetProperty("left", std::format("{:.0f}px", x)), el.SetProperty("top", std::format("{:.0f}px", y));
    if (auto* doc = el.GetOwnerDocument()) doc->UpdateDocument();
    const auto d = el.GetContext() ? el.GetContext()->GetDimensions() : Rml::Vector2i(1280, 720);
    float cx = std::clamp(x, m, std::max(m, float(d.x) - el.GetOffsetWidth() - m)),
          cy = std::clamp(y, m, std::max(m, float(d.y) - el.GetOffsetHeight() - m));
    if (std::abs(cx - x) > 0.5f) el.SetProperty("left", std::format("{:.0f}px", cx));
    if (std::abs(cy - y) > 0.5f) el.SetProperty("top", std::format("{:.0f}px", cy));
    return {cx, cy};
}
void FloatingPanel::update(float dt) {
    if (root_ && view_ && (view_->update(dt), !view_->visible())) close();
}
void FloatingPanel::open(Doc& doc, std::string key, std::string title, std::string_view anchor, FloatingViewAPI* view,
                         PanelHost* host, El* anchorEl) {
    close();
    key_ = std::move(key), anchor_ = anchor, view_ = view;
    anchorEl_ = anchorEl ? anchorEl->GetObserverPtr() : Rml::ObserverPtr<El>{};
    auto* rt = Rgui::mk(*ensureOverlay(doc), "div", "rgui-floating");
    root_ = rt->GetObserverPtr(), hdr_ = Rgui::mk(*rt, "div", "rgui-floating-header");
    Rgui::mk(*hdr_, "span", "rgui-floating-title", title);
    auto* acts = Rgui::mk(*hdr_, "div", "rgui-floating-acts");
    auto* pin = Rgui::mk(*acts, "button", "rgui-floating-btn rgui-floating-pin");
    Rgui::mk(*pin, "img", "rgui-icon-mask")->SetAttribute("src", "icon://pin");
    auto* cls = Rgui::mk(*acts, "button", "rgui-floating-btn rgui-floating-close");
    Rgui::mk(*cls, "img", "rgui-icon-mask")->SetAttribute("src", "icon://close");
    auto* body = Rgui::mk(*rt, "div", "rgui-floating-body");
    if (view_ && host) host->attachStylesheet(view_->stylesheet()), view_->mount(*body, *host);
    auto h = [this](Ev& e) { handle(e); };
    on(ls_, pin, EId::Click, [this](Ev&) { resetPosition(); }, false, true);
    on(ls_, cls, EId::Click, [this](Ev&) { dismiss(); }, false, true);
    for (auto ev : {EId::Mousedown, EId::Mousemove, EId::Mouseup, EId::Keydown}) on(ls_, &doc, ev, h, true);
    mem_.contains(key_) ? void(clampToViewport(*rt, mem_[key_].x, mem_[key_].y)) : place();
}
void FloatingPanel::handle(Ev& e) {
    if (!root_) return;
    auto id = e.GetId();
    auto* t = e.GetTargetElement();
    if (id == EId::Keydown && e.GetParameter<int>("key_identifier", 0) == Rml::Input::KI_ESCAPE) return dismiss();
    if (id == EId::Mouseup) return void(drag_ = false);
    if (id == EId::Mousemove && drag_)
        return void(mem_[key_] = clampToViewport(*root_.get(), e.GetParameter<float>("mouse_x", 0.f) - off_.x,
                                                 e.GetParameter<float>("mouse_y", 0.f) - off_.y));
    if (id == EId::Mousedown && t != root_.get() && !root_->Contains(t)) return dismiss();
    if (id == EId::Mousedown && (t == hdr_ || hdr_->Contains(t)) && t->GetTagName() != "button" &&
        (!t->GetParentNode() || t->GetParentNode()->GetTagName() != "button") && e.GetParameter<int>("button", 0) == 0)
        drag_ = true, off_ = {e.GetParameter<float>("mouse_x", 0.f) - root_->GetAbsoluteLeft(),
                              e.GetParameter<float>("mouse_y", 0.f) - root_->GetAbsoluteTop()};
}
void FloatingPanel::place() {
    auto* doc = root_ ? root_->GetOwnerDocument() : nullptr;
    if (!doc) return;
    doc->UpdateDocument();
    const auto d = doc->GetContext() ? doc->GetContext()->GetDimensions() : Rml::Vector2i(1280, 720);
    const float w = root_->GetOffsetWidth(), h = root_->GetOffsetHeight();
    clampToViewport(
        *root_.get(),
        anchorEl_ ? anchorEl_->GetAbsoluteLeft()
                  : (anchor_.contains("left") ? 12.f : (anchor_ == "center" ? (d.x - w) * .5f : d.x - w - 12.f)),
        anchorEl_ ? anchorEl_->GetAbsoluteTop() + anchorEl_->GetOffsetHeight() + 4.f
                  : (anchor_.contains("top") ? 36.f : (anchor_ == "center" ? (d.y - h) * .5f : d.y - h - 12.f)));
}
void FloatingPanel::close() {
    drag_ = false, ls_.clear();
    if (view_) view_->unmount();
    if (root_ && root_->GetParentNode()) root_->GetParentNode()->RemoveChild(root_.get());
    root_ = anchorEl_ = nullptr, hdr_ = nullptr, view_ = nullptr;
}
El* MenuRenderer::addItem(Popup& p, Doc&, std::string_view l, std::string_view ic, std::string_view r,
                          std::function<void()> a, std::function<void()> sb, bool dis) {
    auto* row = Rgui::mk(*p.el.get(), "div", "rgui-menu-row");
    if (dis) row->SetClass("disabled", true);
    if (!ic.empty() && sv_.icons)
        if (auto e = sv_.icons->find(ic))
            Rgui::mk(*row, "img", e->color ? "rgui-icon-color" : "rgui-icon-mask")
                ->SetAttribute("src", !e->file.empty() ? e->file.generic_string() : "svg:" + e->svg);
    Rgui::mk(*row, "span", "rgui-menu-label", l);
    if (!r.empty()) Rgui::mk(*row, "span", "rgui-menu-shortcut", r);
    if (dis) return row;
    p.rows.push_back(row), p.onAct.push_back(a), p.onSub.push_back(sb);
    if (a) on(p.ls, row, EId::Click, [fn = std::move(a)](Ev&) { fn(); }, false, true);
    if (sb)
        on(p.ls, row, EId::Mouseover, [this, dp = p.dp, row, fn = std::move(sb)](Ev&) {
            if (dp >= 0 && dp < int(popups_.size()) && popups_[dp].activeSub == row) return;
            fn();
            if (dp >= 0 && dp < int(popups_.size())) popups_[dp].activeSub = row;
        });
    else if (p.dp >= 0)
        on(p.ls, row, EId::Mouseover, [this, dp = p.dp](Ev&) {
            if (dp < int(popups_.size()) && (popups_[dp].activeSub || int(popups_.size()) > dp + 1)) {
                popups_[dp].activeSub = nullptr;
                closePopups(dp + 1);
            }
        });
    return row;
}
std::string MenuRenderer::shortcut(NodeId sc, ExportId id) const {
    if (!sv_.tree || !sv_.exports) return {};
    NodeId b = InvalidNodeId;
    for (auto c : sv_.tree.children(sv_.tree.root(sc))) {
        if (sv_.tree.info(c).name != "Actions") continue;
        for (auto a : sv_.tree.children(c))
            if (sv_.tree.info(a).name == "binds") b = a;
    }
    auto vid = b != InvalidNodeId ? sv_.exports.find(b, "view") : InvalidExportId;
    if (vid == InvalidExportId) return {};
    ActionContext ctx{b};
    sv_.exports.invoke(vid, ctx);
    if (ctx.output().empty() || !std::holds_alternative<ActionView>(ctx.output()[0])) return {};
    const auto& tbl = std::get<ActionView>(ctx.output()[0]).as<Table>();
    auto vc = tbl.findColumn("verb"), tc = tbl.findColumn("triggers");
    if (!vc || !tc) return {};
    auto verbs = tbl.column(*vc).values<std::string>(), trigs = tbl.column(*tc).values<std::string>();
    const auto* lnk = sv_.exports.link(id);
    auto n1 = sv_.exports.name(id),
         n2 = (lnk && lnk->target != InvalidExportId) ? sv_.exports.name(lnk->target) : std::string_view{};
    for (size_t i = 0; i < verbs.size() && i < trigs.size(); ++i)
        if (verbs[i] == n1 || (!n2.empty() && (verbs[i] == n2 || verbs[i].ends_with("/" + std::string(n2)))))
            return fmtKey(trigs[i]);
    return {};
}
void MenuRenderer::mountBar(El& c, NodeId g) {
    unmount(), bar_ = c.GetObserverPtr();
    auto* d = c.GetOwnerDocument();
    if (!d || !sv_.tree) return;
    for (const char* zn : {"rgui-header-left", "rgui-header-center", "rgui-header-right"})
        if (auto* el = d->GetElementById(zn); el && c.Contains(el)) el->SetInnerRML("");
    bool z = false;
    for (auto ch : sv_.tree.children(g))
        if (auto* el = d->GetElementById("rgui-header-" + sv_.tree.info(ch).name); el && c.Contains(el))
            z = true, popBar(*el, ch);
    if (!z) popBar(c, g);
}
void MenuRenderer::popBar(El& dst, NodeId g) {
    auto* d = dst.GetOwnerDocument();
    for (auto c : sv_.tree.children(g)) {
        if (auto* v = sv_.resolveView ? sv_.resolveView(c) : nullptr) {
            auto* wp = Rgui::mk(dst, "div", "rgui-menu-view");
            host_.attachStylesheet(v->stylesheet()), v->mount(*wp, host_), barV_.push_back(v);
            continue;
        }
        auto nm = sv_.tree.info(c).name;
        auto* btn = Rgui::mk(dst, "div", "rgui-bar-item");
        Rgui::mk(*btn, "span", "rgui-bar-label", trMenu(sv_.locales, nm));
        btn->SetAttribute("data-name", nm);
        barTriggers_.push_back({btn->GetObserverPtr(), c});
        on(
            barLs_, btn, EId::Click,
            [this, btn, c](Ev&) {
                if (isOpen() && openTrig_.get() == btn) {
                    if (openByHover_) return void(openByHover_ = false);
                    return closePopups(0);
                }
                openPopup(*btn, c, 0);
                openByHover_ = false;
            },
            false, true);
        on(barLs_, btn, EId::Mouseover, [this, btn, c](Ev&) {
            if (openTrig_.get() != btn) openPopup(*btn, c, 0), openByHover_ = true;
        });
    }
    Popup tmp{dst.GetObserverPtr(), -1};
    for (auto id : sv_.exports.owned(g)) addExp(tmp, *d, g, id, -1);
    for (auto& l : tmp.ls) barLs_.push_back(std::move(l));
}
void MenuRenderer::openPopup(El& a, NodeId g, int d) {
    if (auto* doc = a.GetOwnerDocument()) {
        openGrp(*doc, a.GetAbsoluteLeft(), a.GetAbsoluteTop() + a.GetOffsetHeight(), g, d);
        if (d == 0) {
            if (openTrig_) openTrig_->SetClass("open", false);
            openTrig_ = a.GetObserverPtr();
            a.SetClass("open", true);
        }
    }
}
void MenuRenderer::openContextMenu(Doc& d, glm::vec2 pos, NodeId g) { openGrp(d, pos.x, pos.y, g, 0); }
void MenuRenderer::openContextMenu(Doc& d, glm::vec2 pos, std::span<const ContextMenuItem> items) {
    Popup p{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr(), 0};
    for (const auto& it : items) {
        auto fn = [this, cb = it.onSelect] { closePopups(0), cb ? cb() : void(); };
        it.separator ? void(Rgui::mk(*p.el.get(), "div", "rgui-menu-sep"))
                     : void(addItem(p, d, it.label, {}, it.shortcut, std::move(fn), {}, it.disabled));
    }
    show(d, std::move(p), pos.x, pos.y, 0);
}
void MenuRenderer::openGrp(Doc& d, float x, float y, NodeId g, int dp) {
    Popup pop{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr(), dp};
    for (auto id : sv_.exports.owned(g)) addExp(pop, d, g, id, dp);
    for (auto c : sv_.tree.children(g)) {
        if (auto* v = sv_.resolveView ? sv_.resolveView(c) : nullptr) {
            auto* wp = Rgui::mk(*pop.el.get(), "div", "rgui-menu-view");
            host_.attachStylesheet(v->stylesheet()), v->mount(*wp, host_), popV_.emplace_back(dp, v);
            continue;
        }
        auto nm = sv_.tree.info(c).name;
        auto sub = [this, idx = pop.rows.size(), c, dp, &d] {
            auto* r = popups_[dp].rows[idx];
            auto* par = popups_[dp].el.get();
            float vw = float((d.GetContext() ? d.GetContext()->GetDimensions() : Rml::Vector2i(1280, 720)).x),
                  pl = par ? par->GetAbsoluteLeft() : r->GetAbsoluteLeft(),
                  pr =
                      par ? par->GetAbsoluteLeft() + par->GetOffsetWidth() : r->GetAbsoluteLeft() + r->GetOffsetWidth();
            openGrp(d, pr, r->GetAbsoluteTop() - 1.f, c, dp + 1);
            if (int(popups_.size()) > dp + 1)
                if (auto* subEl = popups_[dp + 1].el.get(); subEl && pr + subEl->GetOffsetWidth() > vw)
                    clampToViewport(*subEl, pl - subEl->GetOffsetWidth(), r->GetAbsoluteTop() - 1.f, 0.f);
        };
        auto* row = addItem(pop, d, trMenu(sv_.locales, nm), {}, {}, sub, sub);
        row->SetAttribute("data-name", nm);
        Rgui::mk(*row, "img", "rgui-icon-mask rgui-menu-chev")->SetAttribute("src", "icon://chevron-right");
    }
    show(d, std::move(pop), x, y, dp);
}
void MenuRenderer::addExp(Popup& p, Doc& d, NodeId sc, ExportId id, int dp) {
    const auto* lnk = sv_.exports.link(id);
    auto nm = sv_.exports.name(id);
    std::string lbl = trMenu(sv_.locales, nm);
    const std::string_view barIcon = dp == -1 ? nm : std::string_view{};
    if (sv_.exports.isAlias(id) && (!lnk || lnk->target == InvalidExportId))
        return void(addItem(p, d, lbl, barIcon, {}, {}, {}, true));
    if (sv_.exports.kind(id) != ExportKind::Action) return addParam(p, d, id, nm, dp);
    ExportId targetId = id;
    for (int hop = 0; hop < 16; ++hop) {
        const auto* targetLink = sv_.exports.link(targetId);
        if (!targetLink || targetLink->target == InvalidExportId) break;
        targetId = targetLink->target;
    }
    const auto targetName = sv_.exports.name(targetId);
    const std::string keyText = shortcut(sc, id);
    const std::string rightText = (dp >= 0 && keyText.empty() && targetName == "open_panel") ? "+" : keyText;
    auto* row = addItem(p, d, lbl, barIcon, rightText, {}, {});
    auto rowObs = row->GetObserverPtr();
    on(
        p.ls, row, EId::Click,
        [this, sc, id, rowObs, close = (dp >= 0)](Ev&) {
            if (rowObs && rowObs->IsClassSet("disabled")) return;
            ActionContext ctx{sc};
            sv_.exports.invoke(id, ctx);
            closePopups(0);
            (void)close;
        },
        false, true);
    row->SetAttribute("data-name", std::string(nm));
    if (nm == "close" || targetName == "close") row->SetClass("rgui-menu-close", true);
    if (dp != -1) return;
    if (sv_.icons && sv_.icons->find(nm)) {
        row->SetClass("rgui-bar-icon-only", true);
        row->SetAttribute("title", keyText.empty() ? lbl : lbl + " (" + keyText + ")");
    }
    ExportId countId = InvalidExportId;
    if (const NodeId owner = sv_.exports.owner(targetId); owner != InvalidNodeId)
        countId = sv_.exports.find(owner, std::string(targetName) + "Count");
    Rml::ObserverPtr<El> iconObs;
    if (row->GetNumChildren() > 0 && row->GetChild(0)->GetTagName() == "img")
        iconObs = row->GetChild(0)->GetObserverPtr();
    const bool isMax = nm == "maximize" || targetName == "maximize";
    barItems_.push_back({rowObs, iconObs, countId, isMax});
    sync(false);
}
void MenuRenderer::addParam(Popup& p, Doc& d, ExportId id, std::string_view nm, int dp) {
    auto val = sv_.exports.value(id);
    auto rules = sv_.exports.rules(id);
    auto lbl = trMenu(sv_.locales, nm);
    const std::string_view ic = dp == -1 ? nm : std::string_view{};
    if (val && val->is<bool>() && rules.choices.empty()) {
        auto* row = addItem(p, d, lbl, ic, {}, [this, id] {
            if (auto v = sv_.exports.value(id); v && v->is<bool>())
                (void)sv_.exports.set(sv_.exports.resolveExport(id), Value{!v->get<bool>()});
            closePopups(0);
        });
        row->SetAttribute("data-name", std::string(nm));
        auto* sw = Rgui::mk(*row, "span", val->get<bool>() ? "rgui-menu-switch checked" : "rgui-menu-switch");
        Rgui::mk(*sw, "span", "rgui-menu-switch-thumb");
    } else if (!rules.choices.empty()) {
        int cIdx = p.el ? p.el->GetNumChildren() : 0;
        auto sub = [this, idx = p.rows.size(), id, ch = rules.choices, dp, anc = p.el, cIdx, &d] {
            auto cur = sv_.exports.value(id).value_or(Value{});
            const int subDp = (dp >= 0 && dp < int(popups_.size())) ? dp + 1 : 0;
            Popup sp{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr(), subDp};
            for (const auto& c : ch) {
                auto pick = [this, id, c] { (void)sv_.exports.set(sv_.exports.resolveExport(id), c), closePopups(0); };
                const bool active = c.toString() == cur.toString();
                auto* r = addItem(sp, d, c.toString(), {}, {}, std::move(pick));
                if (active) r->SetClass("checked", true);
            }
            bool inP = dp >= 0 && dp < int(popups_.size());
            El* r = inP ? popups_[dp].rows[idx] : (anc ? anc->GetChild(cIdx) : nullptr);
            El* par = inP ? popups_[dp].el.get() : nullptr;
            float sx = r ? (inP ? (par ? par->GetAbsoluteLeft() + par->GetOffsetWidth()
                                       : r->GetAbsoluteLeft() + r->GetOffsetWidth())
                                : r->GetAbsoluteLeft())
                         : 0.f;
            float sy = r ? (inP ? r->GetAbsoluteTop() - 1.f : r->GetAbsoluteTop() + r->GetOffsetHeight()) : 0.f;
            show(d, std::move(sp), sx, sy, subDp);
        };
        auto* row = addItem(p, d, lbl, ic, val ? val->toString() : "", sub, dp < 0 ? std::function<void()>{} : sub);
        Rgui::mk(*row, "img", "rgui-icon-mask rgui-menu-chev")->SetAttribute("src", "icon://chevron-right");
    } else if (val && (val->is<int64_t>() || val->is<double>())) {
        auto* row = addItem(p, d, lbl, ic, val->toString(), {});
        auto txt = row->GetLastChild()->GetObserverPtr();
        auto bump = [this, id, rules, txt](double dir) { bumpNum(sv_.exports, id, rules, txt, dir); };
        p.onAct.back() = [bump] { bump(1.); };
        on(p.ls, row, EId::Click, [bump](Ev&) { bump(1.); }, false, true);
        for (auto [l, dir] : {std::pair{"-", -1.}, {"+", 1.}})
            on(
                p.ls, Rgui::mk(*row, "button", "rgui-menu-step", l), EId::Click, [bump, dir](Ev&) { bump(dir); }, false,
                true);
    } else
        addItem(p, d, lbl, nm, val ? val->toString() : "", {}, {}, true);
}
void MenuRenderer::key(int k) {
    if (k == Rml::Input::KI_ESCAPE) return closePopups(0);
    if (popups_.empty() || popups_.back().rows.empty()) return;
    auto& p = popups_.back();
    auto stepTop = [&](int delta) {
        if (barTriggers_.size() < 2 || !openTrig_) return false;
        for (size_t i = 0; i < barTriggers_.size(); ++i) {
            if (barTriggers_[i].first.get() == openTrig_.get()) {
                const size_t nxt = (i + size_t(delta) + barTriggers_.size()) % barTriggers_.size();
                if (auto* el = barTriggers_[nxt].first.get()) openPopup(*el, barTriggers_[nxt].second, 0);
                return true;
            }
        }
        return false;
    };
    if (k == Rml::Input::KI_DOWN || k == Rml::Input::KI_UP) {
        if (p.act >= 0) p.rows[p.act]->SetClass("active", false);
        int n = int(p.rows.size()), d = k == Rml::Input::KI_DOWN ? 1 : -1;
        p.act = p.act < 0 ? (d > 0 ? 0 : n - 1) : (p.act + d + n) % n;
        p.rows[p.act]->SetClass("active", true);
    } else if (k == Rml::Input::KI_LEFT) {
        if (popups_.size() > 1) return closePopups(int(popups_.size()) - 1);
        (void)stepTop(-1);
    } else if (k == Rml::Input::KI_RIGHT) {
        if (p.act >= 0 && p.onSub[p.act]) return std::function(p.onSub[p.act])();
        (void)stepTop(1);
    } else if (p.act >= 0 && (k == Rml::Input::KI_RETURN || k == Rml::Input::KI_SPACE) && p.onAct[p.act])
        std::function(p.onAct[p.act])();
}
void MenuRenderer::show(Doc& d, Popup p, float x, float y, int dp) {
    closePopups(dp), clampToViewport(*p.el.get(), x, y, 0.f);
    if (docLs_.empty()) {
        auto out = [this](Ev& e) {
            auto* tgt = e.GetTargetElement();
            if (openTrig_ && (tgt == openTrig_.get() || openTrig_->Contains(tgt))) return;
            for (const auto& q : popups_)
                if (q.el && (tgt == q.el.get() || q.el->Contains(tgt))) return;
            closePopups(0);
        };
        on(docLs_, &d, EId::Mousedown, out, true);
        on(docLs_, &d, EId::Keydown, [this](Ev& e) { key(e.GetParameter<int>("key_identifier", 0)); });
        on(docLs_, &d, EId::Mousemove, [this](Ev& e) {
            if (!openTrig_ || !openByHover_) return;
            const float mx = e.GetParameter<float>("mouse_x", -1.f), my = e.GetParameter<float>("mouse_y", -1.f);
            auto inBox = [&](El* el, float pad) {
                if (!el) return false;
                const float l = el->GetAbsoluteLeft(), t = el->GetAbsoluteTop();
                return mx >= l - pad && mx <= l + el->GetOffsetWidth() + pad && my >= t - pad &&
                       my <= t + el->GetOffsetHeight() + pad;
            };
            if (inBox(openTrig_.get(), 2.f)) return;
            for (auto& q : popups_)
                if (inBox(q.el.get(), 4.f)) return;
            closePopups(0);
        });
    }
    popups_.push_back(std::move(p));
}
void MenuRenderer::closePopups(int dp) {
    if (dp <= 0) {
        docLs_.clear();
        openByHover_ = false;
        if (openTrig_) openTrig_->SetClass("open", false);
        openTrig_ = nullptr;
    } else if (dp - 1 < int(popups_.size())) {
        popups_[dp - 1].activeSub = nullptr;
    }
    std::erase_if(popV_, [&](auto& pv) { return pv.first >= dp && (pv.second->unmount(), true); });
    while (int(popups_.size()) > dp) {
        popups_.back().ls.clear();
        if (auto* el = popups_.back().el.get(); el && el->GetParentNode()) el->GetParentNode()->RemoveChild(el);
        popups_.pop_back();
    }
}
bool MenuRenderer::sync(bool windowMaximized) {
    bool changed = false;
    const bool maxChanged = !lastMaximized_ || *lastMaximized_ != windowMaximized;
    lastMaximized_ = windowMaximized;
    for (const auto& item : barItems_) {
        if (item.countId != InvalidExportId && sv_.exports) {
            const auto v = sv_.exports.value(item.countId);
            const bool dis = !v || (v->is<int64_t>() && v->get<int64_t>() <= 0);
            if (auto* r = item.row.get(); r && r->IsClassSet("disabled") != dis) {
                r->SetClass("disabled", dis);
                changed = true;
            }
        }
        if (item.isMaximize && maxChanged)
            if (auto* ic = item.icon.get()) {
                const std::string_view key = windowMaximized ? "restore" : "maximize";
                ic->SetAttribute("src", sv_.icons ? sv_.icons->sourceFor(key) : "icon://" + std::string(key));
                changed = true;
            }
    }
    return changed;
}
void MenuRenderer::unmount() {
    closePopups(0), barLs_.clear(), barTriggers_.clear(), barItems_.clear(), lastMaximized_.reset();
    for (auto* v : barV_) v->unmount();
    barV_.clear();
    if (bar_) {
        bool zoned = false;
        if (auto* d = bar_->GetOwnerDocument())
            for (const char* zn : {"rgui-header-left", "rgui-header-center", "rgui-header-right"})
                if (auto* el = d->GetElementById(zn); el && bar_->Contains(el)) zoned = true, el->SetInnerRML("");
        if (!zoned) bar_->SetInnerRML("");
    }
    bar_ = nullptr;
}
} // namespace Rgui