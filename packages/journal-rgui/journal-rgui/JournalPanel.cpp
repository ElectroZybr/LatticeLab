#include "JournalPanel.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <RmlUi/Core/Event.h>
#include <rgui/Dom.hpp>
#include <rgui/ui/controls/Controls.hpp>

namespace JournalRgui {
namespace {

std::string objStr(const Lattice::Object& obj, std::string_view key) {
    auto it = obj.find(std::string(key));
    return it != obj.end() ? it->second.toString() : std::string{};
}

} // namespace

JournalPanel::JournalPanel(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root)
    : tree_(tree), exports_(exports), root_(root) {}

std::filesystem::path JournalPanel::stylesheet() const {
    return Rgui::resolvePackageConfig("journal-rgui", "journal-rgui", JOURNAL_RGUI_CONFIG, "journal.css");
}

Lattice::NodeId JournalPanel::findJournal() const {
    if (!tree_) return Lattice::InvalidNodeId;
    for (auto ch : tree_.children(root_))
        if (tree_.info(ch).type == "Journal") return ch;
    return Lattice::InvalidNodeId;
}

void JournalPanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    container_ = &container;
    host_ = &host;
    host_->attachStylesheet(Rgui::Ui::controlsStylesheet());

    auto* wrap = Rgui::mk(*container_, "div", "jrn-panel");
    if (!wrap) return;
    auto* bar = Rgui::mk(*wrap, "div", "jrn-toolbar");
    auto* chips = Rgui::mk(*bar, "div", "jrn-chips");
    for (const char* lvl : {"all", "info", "warning", "error"}) {
        std::string key(lvl);
        auto* ch = Rgui::mk(*chips, "div", key == levelFilter_ ? "jrn-filter active" : "jrn-filter");
        ch->SetAttribute("data-level", key);
        Rgui::mk(*ch, "span", "rgui-bar-label", key);
        barEvents_.on(ch, Rml::EventId::Click, [this, chips, key](Rml::Event&) {
            levelFilter_ = key;
            for (int i = 0; i < chips->GetNumChildren(); ++i)
                if (auto* c = chips->GetChild(i))
                    c->SetClass("active", c->GetAttribute<Rml::String>("data-level", "") == key);
            rebuildRows();
        });
    }
    auto* acts = Rgui::mk(*bar, "div", "jrn-acts");
    for (const auto& [label, actName] : {std::pair{"Mark read", "markRead"}, {"Clear", "clear"}}) {
        auto* btn = Rgui::mk(*acts, "div", "jrn-ghost-btn");
        Rgui::mk(*btn, "span", "rgui-bar-label", label);
        barEvents_.on(btn, Rml::EventId::Click, [this, act = std::string(actName)](Rml::Event&) {
            const auto j = findJournal();
            if (auto id = j != Lattice::InvalidNodeId ? exports_.find(j, act) : Lattice::InvalidExportId;
                id != Lattice::InvalidExportId) {
                Lattice::ActionContext ctx{j};
                try {
                    exports_.invoke(id, ctx);
                } catch (const std::exception&) {}
                lastTotal_ = -1;
                rebuildRows();
            }
        });
    }

    listEl_ = Rgui::mk(*wrap, "div", "jrn-list");
    lastTotal_ = lastUnread_ = -1;
    rebuildRows();
}

void JournalPanel::unmount() {
    barEvents_.clear(), listEl_ = nullptr, host_ = nullptr;
    if (auto* c = std::exchange(container_, nullptr)) c->SetInnerRML("");
}

void JournalPanel::update(float dt) {
    if (!container_ || !exports_ || (pollAccum_ += dt) < 0.25f) return;
    pollAccum_ = 0.0f;
    const auto j = findJournal();
    if (j == Lattice::InvalidNodeId) return;
    auto rd = [&](std::string_view k) -> int64_t {
        const auto id = exports_.find(j, k);
        const auto v = id != Lattice::InvalidExportId ? exports_.value(id) : std::nullopt;
        return (v && v->is<int64_t>()) ? v->get<int64_t>() : 0;
    };
    const int64_t total = rd("totalCount"), unread = rd("unreadCount");
    if (total != lastTotal_ || unread != lastUnread_) lastTotal_ = total, lastUnread_ = unread, rebuildRows();
}

void JournalPanel::rebuildRows() {
    if (!listEl_ || !exports_) return;
    listEl_->SetInnerRML("");
    const auto j = findJournal();
    if (j == Lattice::InvalidNodeId) return void(Rgui::mk(*listEl_, "div", "jrn-empty", "Journal package not active"));
    const auto recentId = exports_.find(j, "recent");
    if (recentId == Lattice::InvalidExportId) return;
    Lattice::ActionContext ctx{j};
    const std::array<Lattice::Value, 1> args{Lattice::Value{int64_t(80)}};
    try {
        exports_.invoke(recentId, ctx, args);
    } catch (const std::exception&) { return; }
    if (ctx.output().empty() || !std::holds_alternative<Lattice::Value>(ctx.output()[0])) return;
    const auto& val = std::get<Lattice::Value>(ctx.output()[0]);
    if (!val.is<Lattice::Array>()) return;
    int shown = 0;
    const auto& arr = val.get<Lattice::Array>();
    for (auto it = arr.rbegin(); it != arr.rend(); ++it) {
        if (!it->is<Lattice::ObjectPtr>() || !it->get<Lattice::ObjectPtr>()) continue;
        const auto& obj = *it->get<Lattice::ObjectPtr>();
        const std::string lvl = Rgui::lowerAscii(objStr(obj, "level"));
        if (levelFilter_ != "all" && lvl != levelFilter_) continue;
        auto* row = Rgui::mk(*listEl_, "div", "jrn-row jrn-lvl-" + lvl);
        Rgui::mk(*row, "span", "jrn-time", objStr(obj, "time"));
        Rgui::mk(*row, "span", "jrn-level", Rgui::upperAscii(lvl));
        Rgui::mk(*row, "span", "jrn-src", objStr(obj, "source"));
        Rgui::mk(*row, "span", "jrn-msg", objStr(obj, "text"));
        ++shown;
    }
    if (shown == 0) Rgui::mk(*listEl_, "div", "jrn-empty", "No journal messages");
}

} // namespace JournalRgui
