#include "Views.hpp"

#include <cctype>
#include <cmath>
#include <memory>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Input.h>
#include <rgui/Dom.hpp>

namespace Rgui::Ui {
namespace {

bool isNumeric(const Lattice::Value& v) { return v.is<int64_t>() || v.is<double>(); }
bool isHexColor(std::string_view s) {
    if (s.size() < 7 || s[0] != '#') return false;
    for (size_t i = 1; i < 7; ++i)
        if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
    return s.size() == 7 || s[7] == ' ';
}

} // namespace

FieldRow ParamField(El& parent, EventScope& scope, ExportsView exports, Lattice::ExportId id, Rgui::PanelHost* host,
                    std::function<void()> onStructureChange) {
    FieldRow out;
    if (!exports || id == NoExport) return out;

    auto* row = Rgui::mk(parent, "div", "rgui-param-row");
    if (!row) return out;
    out.row = row->GetObserverPtr();
    Rgui::mk(*row, "span", "rgui-param-name", exports.name(id));
    auto* ctrl = Rgui::mk(*row, "div", "rgui-param-ctrl");

    if (const auto* lnk = exports.link(id); lnk && !lnk->name.empty()) {
        const bool broken = lnk->target == Lattice::InvalidExportId;
        auto* chip = Rgui::mk(*ctrl, "div", broken ? "rgui-link-chip broken" : "rgui-link-chip");
        Rgui::mk(*chip, "span", "rgui-bar-label", "&" + lnk->name);
        auto* unlink = Rgui::mk(*chip, "span", "rgui-link-unlink", "×");
        scope.on(unlink, Rml::EventId::Click, [exports, id, cb = std::move(onStructureChange)](Rml::Event&) {
            if (auto v = exports.value(id)) (void)exports.set(exports.resolveExport(id), *v);
            if (cb) cb();
        });
        return out;
    }

    const auto val = exports.value(id);
    const auto rules = exports.rules(id);
    if (exports.locked(id)) {
        auto* ro = Rgui::mk(*ctrl, "div", "rgui-readonly", val ? val->toString() : std::string{});
        out.syncFn = [exports, id, obs = ro->GetObserverPtr()]() {
            if (auto* el = obs.get())
                if (auto v = exports.value(id)) el->SetInnerRML(v->toString());
        };
        return out;
    }
    if (!rules.choices.empty()) {
        std::vector<std::string> opts;
        opts.reserve(rules.choices.size());
        for (const auto& c : rules.choices) opts.push_back(c.toString());
        out.control = opts.size() <= 3 ? SegmentedControl(*ctrl, scope, std::move(opts), {}, exports, id)
                                       : Select(*ctrl, scope, std::move(opts), {}, exports, id);
    } else if (val && val->is<bool>()) {
        out.control = Switch(*ctrl, scope, {}, exports, id);
    } else if (val && isNumeric(*val)) {
        if (rules.min && rules.max && std::isfinite(*rules.min) && std::isfinite(*rules.max) &&
            *rules.max > *rules.min) {
            auto* rg = Rgui::mk(*ctrl, "div", "rgui-range");
            auto sl = std::make_shared<Control>(
                NumberSlider(*rg, scope, {.min = *rules.min, .max = *rules.max}, {}, exports, id));
            auto nd = std::make_shared<Control>(NumberDrag(*rg, scope, host, {}, exports, id));
            out.syncFn = [sl, nd]() { sl->sync(), nd->sync(); };
        } else {
            out.control = NumberDrag(*ctrl, scope, host, {}, exports, id);
        }
    } else if (val && val->is<std::string>() && isHexColor(val->get<std::string>())) {
        out.control = ColorPicker(*ctrl, scope, {}, exports, id);
    } else {
        auto* box = Rgui::mk(*ctrl, "div", "rgui-value-input");
        auto* inp = Rgui::mk(*box, "input", "rgui-input");
        inp->SetAttribute("type", "text");
        if (auto* fc = dynamic_cast<Rml::ElementFormControlInput*>(inp)) {
            fc->SetValue(val ? val->toString() : std::string{});
            auto commit = [exports, id, obs = inp->GetObserverPtr()]() {
                if (auto* f = dynamic_cast<Rml::ElementFormControlInput*>(obs.get()))
                    (void)exports.set(exports.resolveExport(id), Lattice::Value{std::string(f->GetValue())});
            };
            scope.on(inp, Rml::EventId::Focus, [bo = box->GetObserverPtr()](Rml::Event&) {
                if (bo) bo->SetClass("focused", true);
            });
            scope.on(inp, Rml::EventId::Blur, [commit, bo = box->GetObserverPtr()](Rml::Event&) {
                if (bo) bo->SetClass("focused", false);
                commit();
            });
            scope.on(inp, Rml::EventId::Keydown, [commit](Rml::Event& ev) {
                const int k = ev.GetParameter<int>("key_identifier", Rml::Input::KI_UNKNOWN);
                if (k == Rml::Input::KI_RETURN || k == Rml::Input::KI_NUMPADENTER) commit();
            });
            out.syncFn = [exports, id, obs = inp->GetObserverPtr()]() {
                auto* el = obs.get();
                if (!el || (el->GetContext() && el->GetContext()->GetFocusElement() == el)) return;
                if (auto* f = dynamic_cast<Rml::ElementFormControlInput*>(el))
                    if (auto v = exports.value(id)) f->SetValue(v->toString());
            };
        }
    }
    return out;
}

El* ActionButton(El& parent, EventScope& scope, ExportsView exports, Lattice::NodeId owner, Lattice::ExportId id) {
    if (!exports || id == NoExport) return nullptr;
    auto* btn = Rgui::mk(parent, "div", "rgui-action-btn");
    if (!btn) return nullptr;
    Rgui::mk(*btn, "span", "rgui-action-label", exports.name(id));
    scope.on(btn, Rml::EventId::Click, [exports, owner, id](Rml::Event&) {
        Lattice::ActionContext ctx{owner};
        try {
            exports.invoke(id, ctx);
        } catch (const std::exception&) {}
    });
    return btn;
}

} // namespace Rgui::Ui
