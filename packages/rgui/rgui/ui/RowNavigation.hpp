#pragma once
#include <algorithm>
#include <functional>
#include <string>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>
#include "EventScope.hpp"

namespace Rgui::Ui {
struct RowNavOptions {
    std::string rowSelector = ".rgui-row";
    std::function<void(Rml::Element&)> onActivate;
};

struct RowNavigation {
    RowNavigation(Rml::Element& container, EventScope& scope, RowNavOptions opts = {}) {
        scope.on(container, Rml::EventId::Keydown,
                 [c = container.GetObserverPtr(), o = std::move(opts)](Rml::Event& ev) { handle(c.get(), o, ev); });
    }

private:
    static Rml::ElementList slots(Rml::Element& row) {
        Rml::ElementList out, raw;
        row.QuerySelectorAll(raw, "input, button, select, .rgui-switch, [data-focus-slot]");
        for (auto* el : raw)
            if (!el->HasAttribute("disabled") && !el->IsClassSet("hidden")) out.push_back(el);
        return out;
    }

    static void handle(Rml::Element* c, const RowNavOptions& o, Rml::Event& ev) {
        using namespace Rml::Input;
        const auto key = static_cast<KeyIdentifier>(ev.GetParameter<int>("key_identifier", KI_UNKNOWN));
        if (!c || key == KI_TAB) return;
        Rml::ElementList rows;
        c->QuerySelectorAll(rows, o.rowSelector);
        std::erase_if(rows, [](auto* r) { return r->IsClassSet("hidden"); });
        Rml::Element* foc = c->GetOwnerDocument() ? c->GetOwnerDocument()->GetFocusLeafNode() : nullptr;
        auto findRow = [&](Rml::Element* e) -> Rml::Element* {
            return !e ? nullptr : (e->Matches(o.rowSelector) ? e : e->Closest(o.rowSelector));
        };
        Rml::Element* row = findRow(foc);
        if (!row) {
            foc = ev.GetTargetElement();
            row = findRow(foc);
        }
        auto it = std::ranges::find(rows, row);
        if (it == rows.end()) return;
        const auto sl = slots(*row);
        auto sit = std::ranges::find(sl, foc);
        const ptrdiff_t rIdx = it - rows.begin(), sIdx = (foc == row || sit == sl.end()) ? -1 : (sit - sl.begin());
        auto* inp = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(foc);
        Rml::Element* dst = nullptr;
        if (key == KI_ESCAPE && sIdx >= 0)
            dst = row;
        else if ((key == KI_RETURN || key == KI_NUMPADENTER) && sIdx < 0)
            return (o.onActivate ? o.onActivate(*row) : (!sl.empty() ? sl[0]->Click() : void())), ev.StopPropagation();
        else if ((key == KI_LEFT || key == KI_RIGHT) &&
                 !(inp && inp->GetAttribute<Rml::String>("type", "text") != "checkbox")) {
            ptrdiff_t nxt = key == KI_RIGHT ? std::min<ptrdiff_t>(sIdx + 1, sl.size() - 1) : sIdx - 1;
            dst = nxt >= 0 && !sl.empty() ? sl[nxt] : row;
        } else if (key == KI_UP || key == KI_DOWN || key == KI_HOME || key == KI_END) {
            ptrdiff_t nr = std::clamp<ptrdiff_t>(
                key == KI_HOME ? 0 : (key == KI_END ? ptrdiff_t(rows.size()) - 1 : rIdx + (key == KI_DOWN ? 1 : -1)), 0,
                rows.size() - 1);
            const auto ns = slots(*rows[nr]);
            dst = sIdx >= 0 && !ns.empty() ? ns[std::min<size_t>(sIdx, ns.size() - 1)] : rows[nr];
        }
        if (dst) dst->Focus(true), dst->ScrollIntoView(false), ev.StopPropagation();
    }
};
} // namespace Rgui::Ui
