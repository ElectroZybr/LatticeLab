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
    "close:M4 4l8 8M12 4l-8 8|minimize:M3 12h10|maximize:M3 3h10v10H3z|restore:M5 5h8v8H5zM3 11V3h8|menu:M2 4h12M2 "
    "8h12M2 12h12|new_window:M3 3h10v10H3zM8 5.5v5M5.5 8h5|"
    "chevron-left:M10 3L5 8l5 5|chevron-right:M6 3l5 5-5 5|chevron-down:M3 6l5 5 5-5|check:M3 8.5l3.5 3.5L13 "
    "4.5|minus:M3 8h10|"
    "folder:M2 4h4l2 2h6v7H2z|file:M4 2h5l3 3v9H4zM9 2v3h3|search:M10 10l4 4M7 3a4 4 0 1 0 0 8a4 4 0 0 0 0-8|"
    "settings:M8 6a2 2 0 1 0 0 4a2 2 0 0 0 0-4M8 2v2M8 12v2M2 8h2M12 8h2|undo:M5 5H2V2M2 5a6 6 0 1 1 1 7|"
    "redo:M11 5h3V2M14 5a6 6 0 1 0-1 7|reset:M3 8a5 5 0 1 1 1.5 3.5M3 4v4h4|pin:M5 2h6l-1 4 2 2v1H4V8l2-2zM8 9v5|"
    "save:M3 2h8l2 2v10H3zM5 2v4h5V2M5 14v-4h6v4|"
    "tree:M3 3h4v3H3zM9 10h4v3H9zM9 4h4v3H9zM5 6v5.5h4M5 5.5h4|"
    "sliders:M2 4h12M2 8h12M2 12h12M5 2.5v3M11 6.5v3M7 10.5v3|"
    "package:M8 2l5.5 3v6L8 14l-5.5-3V5zM2.5 5L8 8l5.5-3M8 8v6|"
    "scene:M8 2l5.5 3v6L8 14l-5.5-3V5zM8 8l5.5-3M8 8v6M8 8L2.5 5|"
    "journal:M3 3h10v10H3zM5.5 6h5M5.5 8.5h5M5.5 11h3";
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
    std::vector<fs::path> pkgs;
    for (const auto& e : fs::directory_iterator(cwd / "packages", ec))
        if (e.is_directory(ec) && fs::is_directory(e.path() / "config" / sub, ec)) pkgs.push_back(e.path());
    std::ranges::sort(pkgs);
    for (const auto& p : pkgs) out.push_back({p / "config" / sub, p.filename().string()});
    for (const auto& r : {cwd / "config" / sub, cwd / "user" / "config" / sub})
        if (fs::is_directory(r, ec)) out.push_back({r, {}});
    return out;
}
void IconCatalog::reload() {
    icons_.clear();
    for (size_t i = 0; i < kIcons.size();) {
        size_t c = kIcons.find(':', i), b = kIcons.find('|', i), e = b == std::string_view::npos ? kIcons.size() : b;
        auto svg = std::format("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16' fill='none' "
                               "stroke='currentColor' stroke-width='1.5'><path d='{}'/></svg>",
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
    if (auto* doc = el.GetOwnerDocument()) doc->UpdateDocument();
    const auto d = el.GetContext() ? el.GetContext()->GetDimensions() : Rml::Vector2i(1280, 720);
    float cx = std::clamp(x, m, std::max(m, float(d.x) - el.GetOffsetWidth() - m)),
          cy = std::clamp(y, m, std::max(m, float(d.y) - el.GetOffsetHeight() - m));
    el.SetProperty("left", std::format("{:.0f}px", cx)), el.SetProperty("top", std::format("{:.0f}px", cy));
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
    if (sb) on(p.ls, row, EId::Mouseover, [fn = std::move(sb)](Ev&) { fn(); });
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
                if (isOpen() && openTrig_.get() == btn) return closePopups(0);
                openPopup(*btn, c, 0);
            },
            false, true);
        on(barLs_, btn, EId::Mouseover, [this, btn, c](Ev&) {
            if (isOpen() && openTrig_.get() != btn) openPopup(*btn, c, 0);
        });
    }
    Popup tmp{dst.GetObserverPtr()};
    for (auto id : sv_.exports.owned(g)) addExp(tmp, *d, g, id, -1);
    for (auto& l : tmp.ls) barLs_.push_back(std::move(l));
}
void MenuRenderer::openPopup(El& a, NodeId g, int d) {
    if (auto* doc = a.GetOwnerDocument()) {
        openGrp(*doc, a.GetAbsoluteLeft(), a.GetAbsoluteTop() + a.GetOffsetHeight() + 2.f, g, d);
        if (d == 0) {
            if (openTrig_) openTrig_->SetClass("open", false);
            openTrig_ = a.GetObserverPtr();
            a.SetClass("open", true);
        }
    }
}
void MenuRenderer::openContextMenu(Doc& d, glm::vec2 pos, NodeId g) { openGrp(d, pos.x, pos.y, g, 0); }
void MenuRenderer::openContextMenu(Doc& d, glm::vec2 pos, std::span<const ContextMenuItem> items) {
    Popup p{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr()};
    for (const auto& it : items) {
        auto fn = [this, cb = it.onSelect] { closePopups(0), cb ? cb() : void(); };
        it.separator ? void(Rgui::mk(*p.el.get(), "div", "rgui-menu-sep"))
                     : void(addItem(p, d, it.label, {}, it.shortcut, std::move(fn), {}, it.disabled));
    }
    show(d, std::move(p), pos.x, pos.y, 0);
}
void MenuRenderer::openGrp(Doc& d, float x, float y, NodeId g, int dp) {
    Popup pop{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr()};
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
            float vw = float((d.GetContext() ? d.GetContext()->GetDimensions() : Rml::Vector2i(1280, 720)).x),
                  rx = r->GetAbsoluteLeft() + r->GetOffsetWidth() + 2.f;
            openGrp(d, rx + 180.f > vw ? r->GetAbsoluteLeft() - 180.f : rx, r->GetAbsoluteTop(), c, dp + 1);
        };
        auto* row = addItem(pop, d, trMenu(sv_.locales, nm), nm, {}, sub, sub);
        Rgui::mk(*row, "img", "rgui-icon-mask rgui-menu-chev")->SetAttribute("src", "icon://chevron-right");
    }
    show(d, std::move(pop), x, y, dp);
}
void MenuRenderer::addExp(Popup& p, Doc& d, NodeId sc, ExportId id, int dp) {
    const auto* lnk = sv_.exports.link(id);
    auto nm = sv_.exports.name(id);
    std::string lbl = trMenu(sv_.locales, nm);
    if (sv_.exports.isAlias(id) && (!lnk || lnk->target == InvalidExportId))
        return void(addItem(p, d, lbl, nm, {}, {}, {}, true));
    if (sv_.exports.kind(id) != ExportKind::Action) return addParam(p, d, id, nm, dp);
    const std::string keyText = shortcut(sc, id);
    auto* row = addItem(p, d, lbl, nm, keyText, {}, {});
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
    if (dp != -1) return;
    if (sv_.icons && sv_.icons->find(nm)) {
        row->SetClass("rgui-bar-icon-only", true);
        row->SetAttribute("title", keyText.empty() ? lbl : lbl + " (" + keyText + ")");
    }
    ExportId targetId = id;
    for (int hop = 0; hop < 16; ++hop) {
        const auto* targetLink = sv_.exports.link(targetId);
        if (!targetLink || targetLink->target == InvalidExportId) break;
        targetId = targetLink->target;
    }
    ExportId countId = InvalidExportId;
    if (const NodeId owner = sv_.exports.owner(targetId); owner != InvalidNodeId)
        countId = sv_.exports.find(owner, std::string(sv_.exports.name(targetId)) + "Count");
    Rml::ObserverPtr<El> iconObs;
    if (row->GetNumChildren() > 0 && row->GetChild(0)->GetTagName() == "img")
        iconObs = row->GetChild(0)->GetObserverPtr();
    const bool isMax = nm == "maximize" || sv_.exports.name(targetId) == "maximize";
    barItems_.push_back({rowObs, iconObs, countId, isMax});
    sync(false);
}
void MenuRenderer::addParam(Popup& p, Doc& d, ExportId id, std::string_view nm, int dp) {
    auto val = sv_.exports.value(id);
    auto rules = sv_.exports.rules(id);
    auto lbl = trMenu(sv_.locales, nm);
    if (val && val->is<bool>() && rules.choices.empty()) {
        auto* row = addItem(p, d, lbl, nm, {}, [this, id] {
            if (auto v = sv_.exports.value(id); v && v->is<bool>())
                (void)sv_.exports.set(sv_.exports.resolveExport(id), Value{!v->get<bool>()});
            closePopups(0);
        });
        auto* sw = Rgui::mk(*row, "span", val->get<bool>() ? "rgui-menu-switch checked" : "rgui-menu-switch");
        Rgui::mk(*sw, "span", "rgui-menu-switch-thumb");
    } else if (!rules.choices.empty()) {
        int cIdx = p.el ? p.el->GetNumChildren() : 0;
        auto sub = [this, idx = p.rows.size(), id, ch = rules.choices, dp, anc = p.el, cIdx, &d] {
            auto cur = sv_.exports.value(id).value_or(Value{});
            Popup sp{Rgui::mk(*ensureOverlay(d), "div", "rgui-popup")->GetObserverPtr()};
            for (const auto& c : ch) {
                auto pick = [this, id, c] { (void)sv_.exports.set(sv_.exports.resolveExport(id), c), closePopups(0); };
                const bool active = c.toString() == cur.toString();
                auto* r = addItem(sp, d, c.toString(), {}, {}, std::move(pick));
                if (active) {
                    r->SetClass("checked", true);
                    Rgui::mk(*r, "img", "rgui-icon-mask rgui-menu-check")
                        ->SetAttribute("src", sv_.icons ? sv_.icons->sourceFor("check") : "icon://check");
                }
            }
            bool inP = dp >= 0 && dp < int(popups_.size());
            El* r = inP ? popups_[dp].rows[idx] : (anc ? anc->GetChild(cIdx) : nullptr);
            float sx = r ? (inP ? r->GetAbsoluteLeft() + r->GetOffsetWidth() + 2.f : r->GetAbsoluteLeft()) : 0.f;
            float sy = r ? (inP ? r->GetAbsoluteTop() : r->GetAbsoluteTop() + r->GetOffsetHeight() + 2.f) : 0.f;
            show(d, std::move(sp), sx, sy, inP ? dp + 1 : 0);
        };
        auto* row = addItem(p, d, lbl, nm, val ? val->toString() : "", sub, dp < 0 ? std::function<void()>{} : sub);
        Rgui::mk(*row, "img", "rgui-icon-mask rgui-menu-chev")->SetAttribute("src", "icon://chevron-right");
    } else if (val && (val->is<int64_t>() || val->is<double>())) {
        auto* row = addItem(p, d, lbl, nm, val->toString(), {});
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
    closePopups(dp), clampToViewport(*p.el.get(), x, y);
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
    }
    popups_.push_back(std::move(p));
}
void MenuRenderer::closePopups(int dp) {
    if (dp <= 0) {
        docLs_.clear();
        if (openTrig_) openTrig_->SetClass("open", false);
        openTrig_ = nullptr;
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