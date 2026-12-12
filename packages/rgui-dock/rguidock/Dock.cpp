#include "Dock.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

#include "GroupBounds.hpp"

namespace RguiDock {
namespace {

constexpr double BoundaryEps = 1e-4;
constexpr double MinGroupFraction = 0.08;

std::string pct(double ratio) { return std::format("{:.4f}%", std::clamp(ratio, 0.0, 1.0) * 100.0); }

std::string upperAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

class GroupFocusListener final : public Rml::EventListener {
public:
    GroupFocusListener(Dock& dock, Group* group) : dock_(dock), group_(group) {}
    void ProcessEvent(Rml::Event&) override { dock_.onGroupFocus(group_); }

private:
    Dock& dock_;
    Group* group_;
};

class TabClickListener final : public Rml::EventListener {
public:
    TabClickListener(Dock& dock, Group* group, std::string panelName)
        : dock_(dock), group_(group), panelName_(std::move(panelName)) {}
    void ProcessEvent(Rml::Event&) override { dock_.onTabClick(group_, panelName_); }

private:
    Dock& dock_;
    Group* group_;
    std::string panelName_;
};

class SplitterDownListener final : public Rml::EventListener {
public:
    SplitterDownListener(Dock& dock, size_t index, Rml::Element* el) : dock_(dock), index_(index), el_(el) {}
    void ProcessEvent(Rml::Event& ev) override {
        if (ev.GetParameter<int>("button", 0) != 0) return;
        dock_.onSplitterDown(index_, el_);
        ev.StopPropagation();
    }

private:
    Dock& dock_;
    size_t index_;
    Rml::Element* el_;
};

class DocPointerMoveListener final : public Rml::EventListener {
public:
    explicit DocPointerMoveListener(Dock& dock) : dock_(dock) {}
    void ProcessEvent(Rml::Event& ev) override {
        dock_.onPointerMove(ev.GetParameter<float>("mouse_x", 0.0f), ev.GetParameter<float>("mouse_y", 0.0f));
    }

private:
    Dock& dock_;
};

class DocPointerUpListener final : public Rml::EventListener {
public:
    explicit DocPointerUpListener(Dock& dock) : dock_(dock) {}
    void ProcessEvent(Rml::Event&) override { dock_.onPointerUp(); }

private:
    Dock& dock_;
};

} // namespace

Dock::Dock(ExportsView exports) : exports_(exports) {}

Dock::~Dock() { unmount(); }

std::filesystem::path Dock::stylesheet() const {
    return Rgui::resolvePackageAsset("rgui-dock", RGUI_DOCK_ASSETS, "dock.rcss");
}

void Dock::setGroups(std::vector<Group*> groups) {
    groups_ = std::move(groups);
    forceRebuild_ = true;
}

void Dock::mount(Rml::Element& container) {
    unmount();
    container_ = &container;
    doc_ = container_->GetOwnerDocument();
    if (doc_) {
        docMoveListener_ = std::make_unique<DocPointerMoveListener>(*this);
        docUpListener_ = std::make_unique<DocPointerUpListener>(*this);
        doc_->AddEventListener(Rml::EventId::Mousemove, docMoveListener_.get(), true);
        doc_->AddEventListener(Rml::EventId::Mouseup, docUpListener_.get(), true);
    }
    forceRebuild_ = true;
    rebuild();
}

void Dock::clearListeners() {
    for (auto& [el, listener] : elementListeners_) {
        if (!el || !listener) continue;
        el->RemoveEventListener(Rml::EventId::Click, listener.get());
        el->RemoveEventListener(Rml::EventId::Mousedown, listener.get());
    }
    elementListeners_.clear();
}

void Dock::unmount() {
    drag_ = {};
    clearListeners();
    for (auto& item : mounted_) {
        if (item.mountedView) {
            item.mountedView->unmount();
            item.mountedView = nullptr;
        }
    }
    mounted_.clear();
    splitters_.clear();
    if (doc_) {
        if (docMoveListener_) doc_->RemoveEventListener(Rml::EventId::Mousemove, docMoveListener_.get(), true);
        if (docUpListener_) doc_->RemoveEventListener(Rml::EventId::Mouseup, docUpListener_.get(), true);
    }
    docMoveListener_.reset();
    docUpListener_.reset();
    doc_ = nullptr;
    rootEl_ = nullptr;
    if (container_) {
        container_->SetInnerRML("");
        container_ = nullptr;
    }
}

bool Dock::structureChanged() const {
    if (forceRebuild_ || mounted_.size() != groups_.size()) return true;
    for (size_t i = 0; i < groups_.size(); ++i) {
        const Group* g = groups_[i];
        const auto& m = mounted_[i];
        if (!g || m.group != g) return true;
        if (m.tabs != g->tabs || m.edge != g->edge) return true;
        Panel* active = g->activePanel();
        Rgui::ViewAPI* view = active ? active->view : nullptr;
        if (m.mountedPanel != active || m.mountedView != view) return true;
        if (m.panelLabels.size() != g->panels.size()) return true;
        for (size_t p = 0; p < g->panels.size(); ++p) {
            if (m.panelLabels[p].first != g->panels[p] ||
                (g->panels[p] && m.panelLabels[p].second != g->panels[p]->label()))
                return true;
        }
    }
    return false;
}

bool Dock::geometryChanged() const {
    if (mounted_.size() != groups_.size()) return true;
    for (size_t i = 0; i < groups_.size(); ++i) {
        if (!groups_[i]) continue;
        const auto s = groups_[i]->sides();
        for (int k = 0; k < 4; ++k)
            if (std::abs(mounted_[i].sides[k] - s[k]) > 1e-6) return true;
    }
    return false;
}

void Dock::update(float dt) {
    if (!container_) return;
    if (structureChanged())
        rebuild();
    else if (geometryChanged())
        applyGeometry();

    for (auto& item : mounted_)
        if (item.mountedView) item.mountedView->update(dt);
}

void Dock::rebuild() {
    if (!container_ || !doc_) return;
    drag_ = {};
    clearListeners();
    for (auto& item : mounted_) {
        if (item.mountedView) {
            item.mountedView->unmount();
            item.mountedView = nullptr;
        }
    }
    mounted_.clear();
    splitters_.clear();
    container_->SetInnerRML("");

    auto rootPtr = doc_->CreateElement("div");
    rootPtr->SetClass("dock-root", true);
    rootEl_ = container_->AppendChild(std::move(rootPtr));

    if (!activeGroup_ || std::ranges::find(groups_, activeGroup_) == groups_.end()) {
        activeGroup_ = nullptr;
        for (Group* g : groups_) {
            if (g && g->tabs != "title") {
                activeGroup_ = g;
                break;
            }
        }
        if (!activeGroup_ && !groups_.empty()) activeGroup_ = groups_.front();
    }

    for (Group* group : groups_) {
        if (!group) continue;
        auto groupPtr = doc_->CreateElement("div");
        groupPtr->SetClass("dock-group", true);
        groupPtr->SetClass("dock-edge-" + group->edge, true);
        if (group == activeGroup_) groupPtr->SetClass("active-group", true);
        Rml::Element* groupEl = rootEl_->AppendChild(std::move(groupPtr));
        {
            auto focusListener = std::make_unique<GroupFocusListener>(*this, group);
            groupEl->AddEventListener(Rml::EventId::Mousedown, focusListener.get());
            elementListeners_.emplace_back(groupEl, std::move(focusListener));
        }

        Panel* active = group->activePanel();

        if (group->tabs != "none") {
            auto headerPtr = doc_->CreateElement("div");
            headerPtr->SetClass("dock-header", true);
            Rml::Element* headerEl = groupEl->AppendChild(std::move(headerPtr));

            if (group->tabs == "title") {
                auto titlePtr = doc_->CreateElement("div");
                titlePtr->SetClass("dock-title", true);
                titlePtr->SetInnerRML(upperAscii(active ? active->label() : std::string_view(group->name)));
                headerEl->AppendChild(std::move(titlePtr));
            } else {
                for (Panel* panel : group->panels) {
                    if (!panel) continue;
                    auto tabPtr = doc_->CreateElement("button");
                    tabPtr->SetClass("dock-tab", true);
                    if (panel == active) tabPtr->SetClass("active", true);
                    tabPtr->SetInnerRML(std::string(panel->label()));
                    Rml::Element* tabEl = headerEl->AppendChild(std::move(tabPtr));
                    auto listener = std::make_unique<TabClickListener>(*this, group, panel->name);
                    tabEl->AddEventListener(Rml::EventId::Click, listener.get());
                    elementListeners_.emplace_back(tabEl, std::move(listener));
                }
            }
        }

        auto bodyPtr = doc_->CreateElement("div");
        bodyPtr->SetClass("dock-body", true);
        Rml::Element* bodyEl = groupEl->AppendChild(std::move(bodyPtr));

        Rgui::ViewAPI* view = active ? active->view : nullptr;
        if (view) {
            Rgui::attachStylesheet(*bodyEl, view->stylesheet());
            view->mount(*bodyEl);
        }

        MountedGroup mg{
            .group = group,
            .rootEl = groupEl,
            .bodyEl = bodyEl,
            .mountedPanel = active,
            .mountedView = view,
            .sides = group->sides(),
            .active = group->active,
            .tabs = group->tabs,
            .edge = group->edge,
            .groupVersion = group->version,
        };
        for (Panel* panel : group->panels)
            mg.panelLabels.emplace_back(panel, panel ? std::string(panel->label()) : std::string{});
        mounted_.push_back(std::move(mg));
    }

    rebuildSplitters();
    applyGeometry();
    forceRebuild_ = false;
}

void Dock::rebuildSplitters() {
    if (!rootEl_ || !doc_) return;
    splitters_.clear();

    // Collect every internal shared boundary segment between adjacent groups.
    for (int axis = 0; axis < 2; ++axis) {
        const int trailing = axis + 2;
        const int across = 1 - axis;
        for (Group* a : groups_) {
            if (!a) continue;
            const auto sa = a->sides();
            const double pos = sa[trailing];
            if (pos <= BoundaryEps || pos >= 1.0 - BoundaryEps) continue;
            for (Group* b : groups_) {
                if (!b || b == a) continue;
                const auto sb = b->sides();
                if (std::abs(sb[axis] - pos) > BoundaryEps) continue;
                const double s = std::max(sa[across], sb[across]);
                const double e = std::min(sa[across + 2], sb[across + 2]);
                if (e - s <= BoundaryEps) continue;

                // Merge into an existing splitter on the same line if adjacent/overlapping.
                bool merged = false;
                for (auto& existing : splitters_) {
                    if (existing.axis == axis && std::abs(existing.position - pos) <= BoundaryEps &&
                        s <= existing.end + BoundaryEps && e >= existing.start - BoundaryEps) {
                        existing.start = std::min(existing.start, s);
                        existing.end = std::max(existing.end, e);
                        existing.pairs.emplace_back(a, b);
                        merged = true;
                        break;
                    }
                }
                if (!merged)
                    splitters_.push_back(
                        Splitter{.axis = axis, .position = pos, .start = s, .end = e, .pairs = {{a, b}}});
            }
        }
    }

    for (size_t i = 0; i < splitters_.size(); ++i) {
        auto divPtr = doc_->CreateElement("div");
        divPtr->SetClass("dock-divider", true);
        divPtr->SetClass(splitters_[i].axis == 0 ? "dock-divider-v" : "dock-divider-h", true);
        splitters_[i].dividerEl = rootEl_->AppendChild(std::move(divPtr));

        auto elPtr = doc_->CreateElement("div");
        elPtr->SetClass("dock-splitter", true);
        elPtr->SetClass(splitters_[i].axis == 0 ? "dock-splitter-v" : "dock-splitter-h", true);
        auto barPtr = doc_->CreateElement("div");
        barPtr->SetClass("dock-splitter-bar", true);
        elPtr->AppendChild(std::move(barPtr));
        Rml::Element* el = rootEl_->AppendChild(std::move(elPtr));
        splitters_[i].element = el;
        auto listener = std::make_unique<SplitterDownListener>(*this, i, el);
        el->AddEventListener(Rml::EventId::Mousedown, listener.get());
        elementListeners_.emplace_back(el, std::move(listener));
    }
}

void Dock::applyGeometry() {
    for (auto& item : mounted_) {
        if (!item.group || !item.rootEl) continue;
        item.sides = item.group->sides();
        const double l = item.sides[0];
        const double t = item.sides[1];
        const double w = std::max(0.0, item.sides[2] - l);
        const double h = std::max(0.0, item.sides[3] - t);
        item.rootEl->SetProperty("left", pct(l));
        item.rootEl->SetProperty("top", pct(t));
        item.rootEl->SetProperty("width", pct(w));
        item.rootEl->SetProperty("height", pct(h));
    }
    for (auto& sp : splitters_) {
        if (!sp.element) continue;
        const int across = 1 - sp.axis;
        double minStart = 1.0;
        double maxEnd = 0.0;
        bool updatedSpan = false;
        for (const auto& [a, b] : sp.pairs) {
            if (!a || !b) continue;
            const auto sa = a->sides();
            const auto sb = b->sides();
            sp.position = sa[sp.axis + 2];
            const double s = std::max(sa[across], sb[across]);
            const double e = std::min(sa[across + 2], sb[across + 2]);
            if (e - s > BoundaryEps) {
                minStart = std::min(minStart, s);
                maxEnd = std::max(maxEnd, e);
                updatedSpan = true;
            }
        }
        if (updatedSpan) {
            sp.start = minStart;
            sp.end = maxEnd;
        }
        auto place = [&](Rml::Element* el) {
            if (!el) return;
            if (sp.axis == 0) {
                el->SetProperty("left", pct(sp.position));
                el->SetProperty("top", pct(sp.start));
                el->SetProperty("height", pct(sp.end - sp.start));
            } else {
                el->SetProperty("top", pct(sp.position));
                el->SetProperty("left", pct(sp.start));
                el->SetProperty("width", pct(sp.end - sp.start));
            }
        };
        place(sp.dividerEl);
        place(sp.element);
    }
}

void Dock::onGroupFocus(Group* group) {
    if (!group || group == activeGroup_) return;
    activeGroup_ = group;
    for (auto& item : mounted_)
        if (item.rootEl) item.rootEl->SetClass("active-group", item.group == activeGroup_);
}

void Dock::onTabClick(Group* group, const std::string& panelName) {
    onGroupFocus(group);
    if (!group || group->active == panelName) return;
    if (exports_.exists() && group->activeExport != Lattice::InvalidExportId)
        (void)exports_.set(exports_.resolveExport(group->activeExport), Lattice::Value{panelName});
    else {
        group->active = panelName;
        ++group->version;
    }
}

void Dock::onSplitterDown(size_t splitterIndex, Rml::Element* splitterEl) {
    if (splitterIndex >= splitters_.size()) return;
    const auto& sp = splitters_[splitterIndex];
    const int axis = sp.axis;
    const int across = 1 - axis;

    std::vector<GroupBounds> bounds;
    bounds.reserve(groups_.size());
    std::vector<std::pair<Group*, int>> targets;

    for (Group* g : groups_) {
        if (!g) continue;
        const auto s = g->sides();
        GroupBounds gb{.sides = s, .moves = {false, false, false, false}};
        const double overlap = std::min(s[across + 2], sp.end) - std::max(s[across], sp.start);
        if (overlap > BoundaryEps) {
            if (std::abs(s[axis] - sp.position) <= BoundaryEps) {
                gb.moves[axis] = true;
                targets.emplace_back(g, axis);
            }
            if (std::abs(s[axis + 2] - sp.position) <= BoundaryEps) {
                gb.moves[axis + 2] = true;
                targets.emplace_back(g, axis + 2);
            }
        }
        bounds.push_back(gb);
    }
    if (targets.empty()) return;

    drag_.active = true;
    drag_.axis = axis;
    drag_.range = groupSideRange(bounds, axis, MinGroupFraction);
    drag_.targets = std::move(targets);
    drag_.splitterEl = splitterEl;
    if (drag_.splitterEl) drag_.splitterEl->SetClass("dragging", true);
    if (rootEl_) rootEl_->SetClass(axis == 0 ? "dragging-v" : "dragging-h", true);
}

void Dock::onPointerMove(float mouseX, float mouseY) {
    if (!drag_.active || !rootEl_) return;
    const float origin = drag_.axis == 0 ? rootEl_->GetAbsoluteLeft() : rootEl_->GetAbsoluteTop();
    const float span = drag_.axis == 0 ? rootEl_->GetClientWidth() : rootEl_->GetClientHeight();
    if (span <= 1.0f) return;

    const double raw = static_cast<double>((drag_.axis == 0 ? mouseX : mouseY) - origin) / static_cast<double>(span);
    const double clamped = std::clamp(raw, drag_.range[0], drag_.range[1]);

    // Write only to free (non-linked) exports; Lattice &-links propagate automatically to followers.
    for (const auto& [group, side] : drag_.targets) {
        if (!group) continue;
        const Lattice::ExportId id = group->sideExports[side];
        if (exports_.exists() && id != Lattice::InvalidExportId) {
            if (exports_.link(id) != nullptr) continue;
            (void)exports_.set(exports_.resolveExport(id), Lattice::Value{clamped});
        } else {
            group->setSide(side, clamped);
            ++group->version;
        }
    }
    applyGeometry();
}

void Dock::onPointerUp() {
    if (!drag_.active) return;
    if (drag_.splitterEl) drag_.splitterEl->SetClass("dragging", false);
    if (rootEl_) {
        rootEl_->SetClass("dragging-v", false);
        rootEl_->SetClass("dragging-h", false);
    }
    drag_ = {};
}

} // namespace RguiDock
