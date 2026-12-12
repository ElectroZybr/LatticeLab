#include "Controls.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Elements/ElementFormControlSelect.h>
#include <RmlUi/Core/Input.h>

namespace Rgui::Ui {
namespace {
using namespace Rml::Input;
using FormIn = Rml::ElementFormControlInput;
using FormSel = Rml::ElementFormControlSelect;
FormIn* asIn(El* e) { return rmlui_dynamic_cast<FormIn*>(e); }
bool wr(Ex ex, ExId id, Lattice::Value v) {
    return !ex.exists() || id == NoExport || bool(ex.set(ex.resolveExport(id), std::move(v)));
}
std::optional<Lattice::Value> rd(Ex ex, ExId id) { return ex.exists() && id != NoExport ? ex.value(id) : std::nullopt; }
double numV(const Lattice::Value& v) { return v.is<int64_t>() ? double(v.get<int64_t>()) : v.get<double>(); }
Lattice::Value numLit(double v, bool i) { return i ? Lattice::Value{int64_t(std::llround(v))} : Lattice::Value{v}; }
KeyIdentifier keyId(Rml::Event& ev) {
    return static_cast<KeyIdentifier>(ev.GetParameter<int>("key_identifier", KI_UNKNOWN));
}
double modM(Rml::Event& e) {
    return e.GetParameter<bool>("alt_key", false) ? 0.1 : (e.GetParameter<bool>("shift_key", false) ? 10.0 : 1.0);
}
std::string pct(double t) { return std::to_string(std::clamp(t, 0.0, 1.0) * 100.0) + "%"; }
std::string rgbCss(uint32_t c) { return std::format("rgb({},{},{})", (c >> 16) & 255, (c >> 8) & 255, c & 255); }
std::optional<Lattice::Value> act(Ex ex, std::string_view p, std::initializer_list<Lattice::Value> a) {
    auto id = findExportByPath(ex, p);
    if (id == NoExport) return std::nullopt;
    try {
        Lattice::ActionContext c;
        ex.invoke(id, c, std::vector<Lattice::Value>(a));
        return (!c.output().empty() && std::holds_alternative<Lattice::Value>(c.output()[0]))
                   ? std::optional{std::get<Lattice::Value>(c.output()[0])}
                   : std::nullopt;
    } catch (...) { return std::nullopt; }
}
double snapV(double v, double st, std::optional<double> mn, std::optional<double> mx, bool i) {
    double s = st > 0 ? std::round(v / st) * st : v;
    return std::clamp(i ? std::round(s) : s, mn.value_or(s), mx.value_or(s));
}
std::string_view trimS(std::string_view s) {
    auto a = s.find_first_not_of(" \t\r\n");
    return a == s.npos ? "" : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}
float relAx(El& el, Rml::Event& ev, bool y) {
    return std::clamp(
        (ev.GetParameter<float>(y ? "mouse_y" : "mouse_x", 0.f) - (y ? el.GetAbsoluteTop() : el.GetAbsoluteLeft())) /
            std::max(1.f, y ? el.GetClientHeight() : el.GetClientWidth()),
        0.f, 1.f);
}
uint32_t hsvRgb(float h, float s, float v) {
    auto c = [&](float n) {
        float k = std::fmod(n + h * 6.f, 6.f);
        return uint32_t(std::lround((v - v * s * std::max(0.f, std::min({k, 4.f - k, 1.f}))) * 255.f));
    };
    return (c(5) << 16) | (c(3) << 8) | c(1);
}
void rgbHsv(uint32_t rgb, float& h, float& s, float& v) {
    float r = ((rgb >> 16) & 255) / 255.f, g = ((rgb >> 8) & 255) / 255.f, b = (rgb & 255) / 255.f,
          mx = std::max({r, g, b}), d = mx - std::min({r, g, b});
    v = mx;
    s = mx > 0 ? d / mx : 0.f;
    h = d <= 1e-5f ? 0.f
                   : (mx == r   ? (g - b) / d + (g < b ? 6 : 0)
                      : mx == g ? (b - r) / d + 2
                                : (r - g) / d + 4) /
                         6.f;
}
El* mk(El& p, const char* tag, const char* cls = "", std::string_view rml = {}) {
    auto* d = p.GetOwnerDocument();
    if (!d) return nullptr;
    auto e = d->CreateElement(tag);
    if (cls && *cls) e->SetAttribute("class", cls);
    if (!rml.empty()) e->SetInnerRML(std::string(rml));
    return p.AppendChild(std::move(e));
}
void attachDrag(El& el, EventScope& s, EventScope& ds, std::function<void(Rml::Event&, bool)> mv,
                std::function<void()> end = {}) {
    s.on(el, Rml::EventId::Mousedown, [&el, &ds, mv = std::move(mv), end = std::move(end)](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", 0) != 0) return;
        mv(ev, true);
        if (auto* d = el.GetOwnerDocument()) {
            ds.on(*d, Rml::EventId::Mousemove, [mv](Rml::Event& m) { mv(m, false); }, true);
            ds.on(
                *d, Rml::EventId::Mouseup,
                [&ds, end](Rml::Event&) {
                    auto finish = end;
                    ds.clear();
                    if (finish) finish();
                },
                true);
        }
    });
}
Control makeCtrl(El* el, Ex ex, ExId id, std::function<void()> sync, std::shared_ptr<void> st = {},
                 ExId sec = NoExport) {
    Control c{el ? el->GetObserverPtr() : Rml::ObserverPtr<El>{}, {}, std::move(sync), std::move(st)};
    c.watch.watch(ex, id, sec);
    c.sync();
    return c;
}
} // namespace

std::filesystem::path controlsStylesheet() { return Rgui::resolvePackageConfig("rgui", "rgui", {}, "controls.css"); }
UnitDisplayInfo describeUnit(Ex ex, int64_t uid) {
    auto o = act(ex, "/Units/describe", {Lattice::Value{uid}});
    if (!o || !o->is<Lattice::Object>()) return {};
    const auto& m = o->require<Lattice::Object>();
    auto s = [&](const char* k) {
        auto it = m.find(k);
        return it != m.end() && it->second.is<std::string>() ? it->second.get<std::string>() : "";
    };
    if (auto u = m.find("unknown"); u != m.end() && u->second.is<bool>() && u->second.get<bool>()) return {};
    std::string sym = s("symbol"), base = s("displayBase");
    return {sym, s("displayPrefix") + (base.empty() ? sym : base), !sym.empty()};
}
int64_t resolveUnit(Ex ex, std::string_view expr) {
    auto o = act(ex, "/Units/resolve", {Lattice::Value{std::string(expr)}});
    return o && o->is<int64_t>() ? o->get<int64_t>() : 0;
}
int64_t divideUnits(Ex ex, int64_t n, int64_t d) {
    auto o = act(ex, "/Units/divide", {Lattice::Value{n}, Lattice::Value{d}});
    return o && o->is<int64_t>() ? o->get<int64_t>() : 0;
}
std::optional<double> convertUnit(Ex ex, double v, std::string_view from, std::string_view to) {
    if (from == to) return v;
    auto o = act(ex, "/Units/convert",
                 {Lattice::Value{v}, Lattice::Value{std::string(from)}, Lattice::Value{std::string(to)}});
    return o && (o->is<double>() || o->is<int64_t>()) ? std::optional{numV(*o)} : std::nullopt;
}
ParamSettingsInfo resolveParamSettings(Ex ex, ExId id, bool create) {
    ParamSettingsInfo ps;
    if (!ex.exists() || id == NoExport) return ps;
    auto r = ex.rules(id);
    bool i = ex.value(id) && ex.value(id)->is<int64_t>();
    ps.min = r.min;
    ps.max = r.max;
    ps.sensitivity = i ? 1.0 : 0.01;
    ps.relativeSensitivity = !i;
    auto out = act(ex, "/ParamSettings/resolve", {Lattice::Value{"#" + std::to_string(id)}, Lattice::Value{create}});
    if (!out || !out->is<Lattice::Object>()) return ps;
    const auto& o = out->require<Lattice::Object>();
    if (auto it = o.find("step"); it != o.end()) ps.step = numV(it->second);
    if (auto it = o.find("sensitivity"); it != o.end()) ps.sensitivity = numV(it->second);
    if (auto it = o.find("min"); it != o.end()) ps.min = numV(it->second);
    if (auto it = o.find("max"); it != o.end()) ps.max = numV(it->second);
    if (auto it = o.find("relativeSensitivity"); it != o.end() && it->second.is<bool>())
        ps.relativeSensitivity = it->second.get<bool>();
    if (auto it = o.find("scale"); it != o.end() && it->second.is<std::string>())
        ps.logScale = it->second.get<std::string>() == "log";
    if (auto it = o.find("unit"); it != o.end() && it->second.is<std::string>())
        ps.unit = it->second.get<std::string>();
    return ps;
}

El* Icon(El& p, std::string_view src, bool color) {
    auto* e = mk(p, "img", color ? "rgui-icon rgui-color" : "rgui-icon rgui-tinted");
    if (e) e->SetAttribute("src", std::string(src));
    return e;
}
El* Button(El& p, EventScope& s, std::string_view lb, std::function<void()> fn, ButtonStyle st, std::string_view ic) {
    static constexpr const char* cls[] = {"rgui-btn", "rgui-btn rgui-btn-icon", "rgui-btn rgui-btn-ghost",
                                          "rgui-btn rgui-chip"};
    El* el = mk(p, "button", cls[size_t(st)]);
    if (!el) return nullptr;
    if (!ic.empty()) Icon(*el, ic);
    if (!lb.empty()) mk(*el, "span", "rgui-btn-label", lb);
    s.on(*el, Rml::EventId::Click, [o = el->GetObserverPtr(), fn = std::move(fn)](Rml::Event&) {
        if (o && !o->HasAttribute("disabled") && fn) fn();
    });
    return el;
}
El* Chip(El& p, EventScope& s, std::string_view lb, bool act, std::function<void()> fn) {
    auto* b = Button(p, s, lb, std::move(fn), ButtonStyle::Chip);
    if (b) b->SetClass("active", act);
    return b;
}
Control Switch(El& p, EventScope& s, BoolCb fn, Ex ex, ExId id) {
    El* el = mk(p, "button", "rgui-switch", "<span class='rgui-switch-thumb'></span>");
    if (!el) return {};
    auto o = el->GetObserverPtr();
    auto tog = [o, ex, id, fn = std::move(fn)](Rml::Event& ev) {
        if (!o || (ev.GetId() == Rml::EventId::Keydown && keyId(ev) != KI_SPACE && keyId(ev) != KI_RETURN)) return;
        bool nx = !o->IsClassSet("checked");
        o->SetClass("checked", nx);
        if (wr(ex, id, Lattice::Value{nx}) && fn) fn(nx);
        ev.StopPropagation();
    };
    s.on(*el, Rml::EventId::Click, tog);
    s.on(*el, Rml::EventId::Keydown, tog);
    return makeCtrl(el, ex, id, [o, ex, id] {
        if (auto v = rd(ex, id); o && v && v->is<bool>()) o->SetClass("checked", v->get<bool>());
    });
}
Control Checkbox(El& p, EventScope& s, std::string_view lb, BoolCb fn, Ex ex, ExId id) {
    El* w = mk(p, "label", "rgui-checkbox", "<input type='checkbox'/><span></span>");
    if (!w) return {};
    if (!lb.empty() && w->GetChild(1)) w->GetChild(1)->SetInnerRML(std::string(lb));
    auto io = w->GetChild(0) ? w->GetChild(0)->GetObserverPtr() : Rml::ObserverPtr<El>{};
    if (io)
        s.on(*io.get(), Rml::EventId::Change, [io, ex, id, fn = std::move(fn)](Rml::Event&) {
            bool v = io && io->HasAttribute("checked");
            if (wr(ex, id, Lattice::Value{v}) && fn) fn(v);
        });
    return makeCtrl(w, ex, id, [io, ex, id] {
        if (auto v = rd(ex, id); io && v && v->is<bool>())
            v->get<bool>() ? io->SetAttribute("checked", "") : io->RemoveAttribute("checked");
    });
}
Control SegmentedControl(El& p, EventScope& s, std::vector<std::string> opts, StrCb fn, Ex ex, ExId id) {
    El* el = mk(p, "div", "rgui-segmented");
    if (!el) return {};
    auto o = el->GetObserverPtr();
    if (opts.empty() && ex.exists() && id != NoExport)
        for (auto& ch : ex.rules(id).choices) opts.push_back(ch.toString());
    for (int i = 0; i < int(opts.size()); ++i)
        if (El* b = mk(*el, "button", "rgui-seg-item", opts[i]))
            s.on(*b, Rml::EventId::Click, [o, ex, id, fn, i](Rml::Event&) {
                if (!o || i >= o->GetNumChildren()) return;
                for (int k = 0; k < o->GetNumChildren(); ++k) o->GetChild(k)->SetClass("active", k == i);
                std::string v = o->GetChild(i)->GetInnerRML();
                if (wr(ex, id, Lattice::Value{v}) && fn) fn(v);
            });
    return makeCtrl(el, ex, id, [o, ex, id] {
        if (auto v = rd(ex, id); o && v && v->is<std::string>())
            for (int k = 0; k < o->GetNumChildren(); ++k)
                o->GetChild(k)->SetClass("active", o->GetChild(k)->GetInnerRML() == v->get<std::string>());
    });
}
Control Select(El& p, EventScope& s, std::vector<std::string> opts, StrCb fn, Ex ex, ExId id) {
    El* el = mk(p, "select", "rgui-select");
    if (!el) return {};
    auto o = el->GetObserverPtr();
    if (opts.empty() && ex.exists() && id != NoExport)
        for (auto& ch : ex.rules(id).choices) opts.push_back(ch.toString());
    if (auto* sel = rmlui_dynamic_cast<FormSel*>(el))
        for (auto& opt : opts) sel->Add(opt, opt);
    s.on(*el, Rml::EventId::Change, [o, ex, id, fn = std::move(fn)](Rml::Event&) {
        if (auto* sel = rmlui_dynamic_cast<FormSel*>(o.get())) {
            std::string v = sel->GetValue();
            if (wr(ex, id, Lattice::Value{v}) && fn) fn(v);
        }
    });
    return makeCtrl(el, ex, id, [o, ex, id] {
        if (auto* sel = rmlui_dynamic_cast<FormSel*>(o.get()))
            if (auto v = rd(ex, id); v && v->is<std::string>()) sel->SetValue(v->get<std::string>());
    });
}

struct NumState {
    Rml::ObserverPtr<El> el;
    Ex ex;
    ExId id = NoExport;
    NumCb fn;
    Rgui::PanelHost* host = nullptr;
    double val = 0, v0 = 0;
    std::string natU, dispU;
    bool isInt = false, edit = false, down = false, drag = false;
    EventScope ds;
    ParamSettingsInfo ps;
    float x0 = 0;
    ~NumState() { endDrag(); }
    void endDrag() {
        if (drag && host) host->setPointerLock(false);
        down = drag = false;
        ds.clear();
    }
    void sync(bool force = false) {
        if (edit && !force) return;
        auto v = rd(ex, id);
        if (!v || (!v->is<double>() && !v->is<int64_t>())) return;
        isInt = v->is<int64_t>();
        val = numV(*v);
        auto info = ex.unit(id) ? describeUnit(ex, ex.unit(id)) : UnitDisplayInfo{};
        natU = info.valid ? info.symbol : std::string(ex.unitSymbol(id));
        dispU = info.valid ? info.displaySymbol : natU;
        double shown = (!natU.empty() && !dispU.empty()) ? convertUnit(ex, val, natU, dispU).value_or(val) : val;
        if (auto* i = asIn(el->GetChild(0))) i->SetValue(Lattice::formatNumber(shown));
        if (auto* u = el->GetChild(1)) {
            u->SetInnerRML(dispU);
            u->SetClass("hidden", dispU.empty());
        }
        el->SetClass("invalid", false);
    }
    void commit() {
        auto* i = asIn(el ? el->GetChild(0) : nullptr);
        if (!i) return;
        std::string txt = i->GetValue();
        auto sv = trimS(txt);
        if (sv.starts_with('&') && ex.exists() && id != NoExport)
            return el->SetClass("invalid", !wr(ex, id, Lattice::Value{std::string(sv)}));
        char* end = nullptr;
        double p = std::strtod(txt.c_str(), &end);
        std::string_view ut = (end && end != txt.c_str()) ? trimS(end) : "";
        auto c = (!ut.empty() && !natU.empty())
                     ? convertUnit(ex, p, ut, natU)
                     : ((!dispU.empty() && !natU.empty()) ? convertUnit(ex, p, dispU, natU) : std::optional{p});
        bool ok = end && end != txt.c_str() && std::isfinite(p) && c && wr(ex, id, numLit(*c, isInt));
        el->SetClass("invalid", !ok);
        if (ok) {
            val = *c;
            if (fn) fn(val);
            sync(true);
        }
    }
    void onIn(Rml::Event& ev) {
        if (ev.GetId() == Rml::EventId::Focus) {
            edit = true;
            if (auto* i = asIn(el->GetChild(0))) i->Select();
            return;
        }
        if (ev.GetId() == Rml::EventId::Blur) {
            if (edit) {
                edit = false;
                commit();
            }
            return;
        }
        auto k = keyId(ev);
        if (k != KI_RETURN && k != KI_NUMPADENTER && k != KI_ESCAPE) return;
        edit = false;
        k == KI_ESCAPE ? sync(true) : commit();
        el->GetChild(0)->Blur();
        ev.StopPropagation();
    }
    void onDrag(Rml::Event& ev, bool start) {
        auto* doc = el ? el->GetOwnerDocument() : nullptr;
        if (start) {
            if (doc && doc->GetFocusLeafNode() == el->GetChild(0)) return;
            down = true;
            drag = false;
            x0 = ev.GetParameter<float>("mouse_x", 0.f);
            v0 = val;
            ps = resolveParamSettings(ex, id);
            if (doc)
                ds.on(
                    *doc, Rml::EventId::Keydown,
                    [this](Rml::Event& kv) {
                        if (keyId(kv) == KI_ESCAPE) endDrag();
                    },
                    true);
            return;
        }
        float dx = ev.GetParameter<float>("mouse_x", 0.f) - x0;
        if (!down || (!drag && std::abs(dx) < 3.f)) return;
        if (!drag) {
            drag = true;
            if (host) host->setPointerLock(true);
            el->GetChild(0)->Blur();
        }
        double v = snapV(
            v0 + double(dx) * (ps.relativeSensitivity ? ps.sensitivity * std::max(1.0, std::abs(v0)) : ps.sensitivity) *
                     modM(ev),
            ps.step, ps.min, ps.max, isInt);
        if (wr(ex, id, numLit(v, isInt))) {
            sync(true);
            val = v;
            if (fn) fn(v);
        }
    }
};
static Control makeNumCtrl(El& p, EventScope& s, Rgui::PanelHost* host, bool drag, NumCb fn, Ex ex, ExId id) {
    auto st = std::make_shared<NumState>();
    st->ex = ex;
    st->id = id;
    st->fn = std::move(fn);
    st->host = host;
    El* r = mk(p, "div", drag ? "rgui-value-input rgui-number-drag" : "rgui-value-input",
               "<input type='text' class='rgui-input'/><span class='rgui-unit'></span>");
    if (!r || !r->GetChild(0)) return {};
    st->el = r->GetObserverPtr();
    for (auto eid : {Rml::EventId::Focus, Rml::EventId::Blur, Rml::EventId::Keydown})
        s.on(*r->GetChild(0), eid, [st](Rml::Event& ev) { st->onIn(ev); });
    if (drag)
        attachDrag(*r, s, st->ds, [st](Rml::Event& ev, bool start) { st->onDrag(ev, start); }, [st] { st->endDrag(); });
    return makeCtrl(r, ex, id, [st] { st->sync(false); }, st, findExportByPath(ex, "/Units/revision"));
}
Control ValueInput(El& p, EventScope& s, NumCb fn, Ex ex, ExId id) {
    return makeNumCtrl(p, s, nullptr, false, std::move(fn), ex, id);
}
Control NumberDrag(El& p, EventScope& s, Rgui::PanelHost* host, NumCb fn, Ex ex, ExId id) {
    return makeNumCtrl(p, s, host, true, std::move(fn), ex, id);
}

struct SliderState {
    Rml::ObserverPtr<El> el;
    Ex ex;
    ExId id = NoExport;
    EventScope ds;
    NumCb fn;
    SliderOpts o;
    double val = 0;
    void setVal(double v) {
        val = std::clamp(v, o.min, o.max);
        auto* tr = el ? el->GetChild(0) : nullptr;
        if (!tr || o.max <= o.min) return;
        double t = o.log && val > 0 ? (std::log(val) - std::log(o.min)) / (std::log(o.max) - std::log(o.min))
                                    : (val - o.min) / (o.max - o.min);
        if (tr->GetChild(0)) tr->GetChild(0)->SetProperty("width", pct(t));
        if (tr->GetChild(1)) tr->GetChild(1)->SetProperty("left", pct(t));
    }
    void apply(double nv) {
        nv = snapV(nv, o.step, o.min, o.max, o.isInt);
        setVal(nv);
        if (wr(ex, id, numLit(nv, o.isInt)) && fn) fn(nv);
    }
    void onKey(Rml::Event& ev) {
        auto k = keyId(ev);
        if (k == KI_HOME || k == KI_END) {
            apply(k == KI_HOME ? o.min : o.max);
            ev.StopPropagation();
            return;
        }
        if (k == KI_LEFT || k == KI_RIGHT) {
            apply(val + (k == KI_RIGHT ? 1 : -1) * (o.step > 0 ? o.step : (o.max - o.min) * 0.05) * modM(ev));
            ev.StopPropagation();
        }
    }
};
Control NumberSlider(El& p, EventScope& s, SliderOpts opts, NumCb fn, Ex ex, ExId id) {
    if (ex.exists() && id != NoExport) {
        auto ps = resolveParamSettings(ex, id);
        auto v = rd(ex, id);
        opts = {ps.min.value_or(opts.min), ps.max.value_or(opts.max), ps.step > 0 ? ps.step : opts.step,
                ps.logScale || opts.log, opts.isInt || (v && v->is<int64_t>())};
    }
    opts.log = opts.log && opts.min > 0 && opts.max > opts.min;
    auto st = std::make_shared<SliderState>();
    st->ex = ex;
    st->id = id;
    st->fn = std::move(fn);
    st->o = opts;
    st->val = opts.min;
    El* r = mk(p, "div", "rgui-slider",
               "<div class='rgui-slider-track'><div class='rgui-slider-fill'></div><div "
               "class='rgui-slider-thumb'></div></div>");
    if (!r) return {};
    st->el = r->GetObserverPtr();
    attachDrag(*r, s, st->ds, [st](Rml::Event& ev, bool) {
        if (auto* tr = st->el ? st->el->GetChild(0) : nullptr) {
            double t = relAx(*tr, ev, false);
            st->apply(st->o.log ? std::exp(std::log(st->o.min) + t * (std::log(st->o.max) - std::log(st->o.min)))
                                : (st->o.min + t * (st->o.max - st->o.min)));
        }
    });
    s.on(*r, Rml::EventId::Keydown, [st](Rml::Event& ev) { st->onKey(ev); });
    st->setVal(st->val);
    return makeCtrl(
        r, ex, id,
        [st] {
            if (auto v = rd(st->ex, st->id); v && (v->is<double>() || v->is<int64_t>())) st->setVal(numV(*v));
        },
        st);
}

struct ColorState {
    Rml::ObserverPtr<El> el;
    Ex ex;
    ExId id = NoExport;
    EventScope ds;
    std::function<void(Lattice::TextStyle)> fn;
    Lattice::TextStyle style;
    float h = 0, s = 1, v = 1;
    void apply(Lattice::TextStyle ts, bool emit = false) {
        style = ts;
        if (ts.color.kind == Lattice::TextColor::Kind::Rgb) rgbHsv(ts.color.value, h, s, v);
        if (!el) return;
        if (auto* sw = el->GetChild(0))
            sw->SetProperty("background-color",
                            rgbCss(ts.color.kind == Lattice::TextColor::Kind::Rgb ? ts.color.value : hsvRgb(h, s, v)));
        if (auto* inp = asIn(el->GetChild(1))) inp->SetValue(Lattice::textStyleString(style));
        if (auto* pop = el->GetChild(2); pop && pop->GetChild(0) && pop->GetChild(1)) {
            pop->GetChild(0)->SetProperty("decorator",
                                          "horizontal-gradient(rgb(255,255,255) " + rgbCss(hsvRgb(h, 1.f, 1.f)) + ")");
            if (auto* k = pop->GetChild(0)->GetChild(1)) {
                k->SetProperty("left", pct(s));
                k->SetProperty("top", pct(1.f - v));
            }
            if (auto* k = pop->GetChild(1)->GetChild(0)) k->SetProperty("left", pct(h));
        }
        if (emit && wr(ex, id, Lattice::Value{Lattice::textStyleString(style)}) && fn) fn(style);
    }
    void pad(EventScope& sc, El* box, bool isSv) {
        if (box)
            attachDrag(*box, sc, ds, [this, box, isSv](Rml::Event& ev, bool) {
                float rx = relAx(*box, ev, false), ry = relAx(*box, ev, true);
                if (isSv) {
                    s = rx;
                    v = 1.f - ry;
                } else
                    h = rx;
                style.color = Lattice::TextColor::rgb(hsvRgb(h, s, v));
                apply(style, true);
            });
    }
    void onKey(El* tx, El* pop, Rml::Event& ev) {
        if (keyId(ev) == KI_ESCAPE) {
            if (pop) pop->SetClass("hidden", true);
            ev.StopPropagation();
            return;
        }
        if (keyId(ev) == KI_RETURN || keyId(ev) == KI_NUMPADENTER) {
            if (auto* inp = asIn(tx)) try {
                    apply(Lattice::parseTextStyle(inp->GetValue()), true);
                    el->SetClass("invalid", false);
                } catch (...) { el->SetClass("invalid", true); }
            ev.StopPropagation();
        }
    }
};
Control ColorPicker(El& p, EventScope& s, std::function<void(Lattice::TextStyle)> fn, Ex ex, ExId id) {
    auto st = std::make_shared<ColorState>();
    st->ex = ex;
    st->id = id;
    st->fn = std::move(fn);
    El* r = mk(p, "div", "rgui-color-picker",
               "<button class='rgui-color-swatch'></button><input type='text' class='rgui-input rgui-color-text'/><div "
               "class='rgui-color-popover hidden'><div class='rgui-color-sv'><div class='rgui-color-sv-v'></div><div "
               "class='rgui-color-sv-knob'></div></div><div class='rgui-color-hue'><div "
               "class='rgui-color-hue-knob'></div></div></div>");
    if (!r) return {};
    st->el = r->GetObserverPtr();
    El *sw = r->GetChild(0), *tx = r->GetChild(1), *pop = r->GetChild(2), *sv = pop ? pop->GetChild(0) : nullptr,
       *hu = pop ? pop->GetChild(1) : nullptr;
    if (sv && sv->GetChild(0)) sv->GetChild(0)->SetProperty("decorator", "vertical-gradient(rgba(0,0,0,0) rgb(0,0,0))");
    if (hu)
        hu->SetProperty("decorator", "horizontal-gradient(rgb(255,0,0) rgb(255,255,0) rgb(0,255,0) rgb(0,255,255) "
                                     "rgb(0,0,255) rgb(255,0,255) rgb(255,0,0))");
    if (sw)
        s.on(*sw, Rml::EventId::Click, [pop](Rml::Event&) {
            if (pop) pop->SetClass("hidden", !pop->IsClassSet("hidden"));
        });
    if (tx) s.on(*tx, Rml::EventId::Keydown, [st, tx, pop](Rml::Event& ev) { st->onKey(tx, pop, ev); });
    st->pad(s, sv, true);
    st->pad(s, hu, false);
    s.on(*r, Rml::EventId::Keydown, [pop](Rml::Event& ev) {
        if (keyId(ev) == KI_ESCAPE && pop) pop->SetClass("hidden", true);
    });
    st->apply(st->style);
    return makeCtrl(
        r, ex, id,
        [st] {
            if (auto v = rd(st->ex, st->id); v && v->is<std::string>()) try {
                    st->apply(Lattice::parseTextStyle(v->get<std::string>()));
                } catch (...) {}
        },
        st);
}
} // namespace Rgui::Ui
