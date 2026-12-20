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

FieldRow ParamField(El& parent, EventScope& scope, Lattice::ExportsView exports, Lattice::ExportId id,
                    Rgui::PanelHost* host, std::function<void()> onStructureChange,
                    std::function<void(Lattice::NodeId)> onNavigate, bool modified, std::function<void()> onRevert) {
    FieldRow out;
    if (!exports || id == NoExport) return out;

    auto* row = Rgui::mk(parent, "div", "rgui-param-row");
    if (!row) return out;
    out.row = row->GetObserverPtr();
    auto* nameEl = Rgui::mk(*row, "span", "rgui-param-name", exports.name(id));
    auto* ctrl = Rgui::mk(*row, "div", "rgui-param-ctrl");

    const auto* lnk = exports.link(id);
    const bool linked = lnk && !lnk->name.empty();
    const bool isAlias = exports.isAlias(id);
    const bool broken = linked && lnk->target == Lattice::InvalidExportId;
    const bool hasComponent = linked && lnk->component >= 0;
    Lattice::ExportId editId = id;
    if (linked && !broken && !hasComponent) {
        for (int hop = 0; hop < 16; ++hop) {
            const auto* curLnk = exports.link(editId);
            if (!curLnk || curLnk->target == Lattice::InvalidExportId || curLnk->target == editId) break;
            editId = curLnk->target;
        }
    }
    if (linked) {
        row->SetClass("linked", true);
        if (broken) row->SetClass("broken", true);
        if (!broken && nameEl && onNavigate) {
            const Lattice::ExportId navTarget = hasComponent ? lnk->target : editId;
            if (const auto targetNode = exports.owner(navTarget); targetNode != Lattice::InvalidNodeId) {
                nameEl->SetClass("rgui-param-source", true);
                nameEl->SetAttribute("title", lnk->name);
                scope.on(nameEl, Rml::EventId::Click,
                         [cb = std::move(onNavigate), targetNode](Rml::Event&) { cb(targetNode); });
            }
        }
    }

    const bool locked = exports.locked(id);
    auto* act = Rgui::mk(*ctrl, "div", "rgui-param-action");
    if (act && linked && !isAlias && !locked) {
        auto* unl = Rgui::mk(*act, "button", "rgui-param-unlink");
        unl->SetAttribute("title", "Unlink (" + lnk->name + ")");
        Rgui::mk(*unl, "img", "rgui-icon")->SetAttribute("src", "icon://unlink");
        scope.on(unl, Rml::EventId::Click, [exports, id, cb = std::move(onStructureChange)](Rml::Event&) {
            if (auto v = exports.value(id)) (void)exports.set(exports.resolveExport(id), *v);
            if (cb) cb();
        });
    } else if (act && !linked && !locked && modified && onRevert) {
        auto* rev = Rgui::mk(*act, "button", "rgui-param-revert");
        rev->SetAttribute("title", "Revert to configured");
        Rgui::mk(*rev, "img", "rgui-icon")->SetAttribute("src", "icon://revert");
        scope.on(rev, Rml::EventId::Click, [cb = std::move(onRevert)](Rml::Event&) { cb(); });
    }

    if (broken) {
        Rgui::mk(*ctrl, "div", "rgui-readonly", "&" + lnk->name + " (missing)");
        return out;
    }
    const auto val = exports.value(id);
    const auto rules = exports.rules(id);
    if (locked) {
        auto* ro = Rgui::mk(*ctrl, "input", "rgui-readonly");
        if (!ro) return out;
        ro->SetAttribute("type", "text");
        if (auto* fc = dynamic_cast<Rml::ElementFormControlInput*>(ro))
            fc->SetValue(val ? val->toString() : std::string{});
        scope.on(
            ctrl, Rml::EventId::Textinput,
            [roObs = ro->GetObserverPtr()](Rml::Event& ev) {
                if (roObs && ev.GetTargetElement() == roObs.get()) ev.StopImmediatePropagation();
            },
            true);
        scope.on(
            ctrl, Rml::EventId::Keydown,
            [roObs = ro->GetObserverPtr()](Rml::Event& ev) {
                if (!roObs || ev.GetTargetElement() != roObs.get()) return;
                using namespace Rml::Input;
                const int k = ev.GetParameter<int>("key_identifier", KI_UNKNOWN);
                const bool mod = ev.GetParameter<bool>("ctrl_key", false) || ev.GetParameter<bool>("meta_key", false);
                const bool allowed = k == KI_LEFT || k == KI_RIGHT || k == KI_HOME || k == KI_END || k == KI_LSHIFT ||
                                     k == KI_RSHIFT || k == KI_LCONTROL || k == KI_RCONTROL || k == KI_LMETA ||
                                     k == KI_RMETA || k == KI_TAB || k == KI_ESCAPE ||
                                     (mod && (k == KI_A || k == KI_C));
                if (!allowed) ev.StopImmediatePropagation();
            },
            true);
        out.syncFn = [exports, id, obs = ro->GetObserverPtr()]() {
            auto* el = obs.get();
            if (!el || (el->GetContext() && el->GetContext()->GetFocusElement() == el)) return;
            if (auto* fc = dynamic_cast<Rml::ElementFormControlInput*>(el))
                if (auto v = exports.value(id)) fc->SetValue(v->toString());
        };
        return out;
    }
    if (!rules.choices.empty()) {
        std::vector<std::string> opts;
        opts.reserve(rules.choices.size());
        for (const auto& c : rules.choices) opts.push_back(c.toString());
        out.control = Select(*ctrl, scope, std::move(opts), {}, exports, editId);
    } else if (val && val->is<bool>()) {
        out.control = Switch(*ctrl, scope, {}, exports, editId);
    } else if (val && isNumeric(*val)) {
        if (rules.min && rules.max && std::isfinite(*rules.min) && std::isfinite(*rules.max) &&
            *rules.max > *rules.min) {
            auto* rg = Rgui::mk(*ctrl, "div", "rgui-range");
            auto sl = std::make_shared<Control>(
                NumberSlider(*rg, scope, {.min = *rules.min, .max = *rules.max}, {}, exports, editId));
            auto nd = std::make_shared<Control>(NumberDrag(*rg, scope, host, {}, exports, editId));
            out.syncFn = [sl, nd]() { sl->sync(), nd->sync(); };
        } else {
            out.control = NumberDrag(*ctrl, scope, host, {}, exports, editId);
        }
    } else if (val && val->is<std::string>() && isHexColor(val->get<std::string>())) {
        out.control = ColorPicker(*ctrl, scope, {}, exports, editId);
    } else {
        auto* box = Rgui::mk(*ctrl, "div", "rgui-value-input");
        auto* inp = Rgui::mk(*box, "input", "rgui-input");
        inp->SetAttribute("type", "text");
        if (auto* fc = dynamic_cast<Rml::ElementFormControlInput*>(inp)) {
            fc->SetValue(val ? val->toString() : std::string{});
            auto commit = [exports, editId, obs = inp->GetObserverPtr()]() {
                if (auto* f = dynamic_cast<Rml::ElementFormControlInput*>(obs.get()))
                    (void)exports.set(exports.resolveExport(editId), Lattice::Value{std::string(f->GetValue())});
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

El* ActionButton(El& parent, EventScope& scope, Lattice::ExportsView exports, Lattice::NodeId owner,
                 Lattice::ExportId id) {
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
