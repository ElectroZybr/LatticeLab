#include "Dock.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <unordered_map>
#include <unordered_set>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <lattice-messages/Messages.hpp>
#include <rgui/Dom.hpp>

namespace RguiDock {
namespace {

constexpr double MinGroupFraction = 0.08;
constexpr double HeaderStripPx = 30.0;

std::string pct(double ratio) { return std::format("{:.4f}%", std::clamp(ratio, 0.0, 1.0) * 100.0); }

DragMode dragModeFromEvent(Rml::Event& ev) {
    if (ev.GetParameter<bool>("ctrl_key", false)) return DragMode::Tear;
    if (ev.GetParameter<bool>("shift_key", false)) return DragMode::Through;
    return DragMode::Line;
}

std::string badgeText(std::string_view label) {
    std::string out;
    for (char c : label) {
        if (!std::isalnum(static_cast<unsigned char>(c))) continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        if (out.size() >= 2) break;
    }
    return out.empty() ? std::string("?") : out;
}

} // namespace

Dock::~Dock() {
    unmount();
    for (Group* g : groups_)
        if (g && g->siblings == &groups_) g->siblings = nullptr;
}

std::filesystem::path Dock::stylesheet() const {
    return Rgui::resolvePackageConfig("rgui-dock", "rgui-dock", RGUI_DOCK_CONFIG, "dock.css");
}

void Dock::setGroups(std::vector<Group*> groups) {
    for (Group* g : groups_)
        if (g && g->siblings == &groups_) g->siblings = nullptr;
    groups_ = std::move(groups);
    for (Group* g : groups_)
        if (g) g->siblings = &groups_;
}

Rgui::UnderlayRegion Dock::underlayRegion(glm::uvec2 fullSize) const noexcept {
    return computeUnderlayRegion(buildBounds(), fullSize, opaquePanels);
}

void Dock::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    host_ = &host;
    container_ = &container;
    doc_ = container_->GetOwnerDocument();
    if (doc_) {
        docEvents_.on(
            doc_, Rml::EventId::Mousemove,
            [this](Rml::Event& ev) {
                onPointerMove(ev.GetParameter<float>("mouse_x", 0.0f), ev.GetParameter<float>("mouse_y", 0.0f));
            },
            true);
        docEvents_.on(doc_, Rml::EventId::Mouseup, [this](Rml::Event&) { onPointerUp(); }, true);
    }
    rebuild();
}

void Dock::unmount() {
    pendingTransfer_.first = Lattice::InvalidNodeId;
    docEvents_.clear();
    clearLayout();
    doc_ = nullptr;
    rootEl_ = nullptr;
    container_ = nullptr;
}

void Dock::clearLayout() {
    drag_ = {};
    handleEvents_.clear();
    domEvents_.clear();
    for (auto& item : mounted_)
        if (item.mountedView) item.mountedView->unmount();
    mounted_.clear();
    handles_.clear();
    corners_.clear();
    if (container_) container_->SetInnerRML("");
}

bool Dock::structureChanged() const {
    if (mounted_.size() != groups_.size()) return true;
    for (size_t i = 0; i < groups_.size(); ++i) {
        const Group* g = groups_[i];
        const auto& m = mounted_[i];
        if (!g || m.group != g || m.tabs != g->tabs || m.edge != g->edge) return true;
        Panel* active = g->activePanel();
        if (m.mountedPanel != active || m.mountedView != (active ? active->view : nullptr)) return true;
        if (m.panelLabels.size() != g->panels.size()) return true;
        for (size_t p = 0; p < g->panels.size(); ++p)
            if (m.panelLabels[p].first != g->panels[p] ||
                (g->panels[p] && m.panelLabels[p].second != g->panels[p]->label()))
                return true;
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
    if (structureChanged()) {
        rebuild();
    } else {
        for (auto& m : mounted_) {
            if (!m.group || m.collapsed == m.group->collapsed) continue;
            applyCollapseTransition(m.group, m.group->collapsed);
            m.collapsed = m.group->collapsed;
            if (m.rootEl) m.rootEl->SetClass("collapsed", m.collapsed);
        }
        const float rw = rootEl_ ? rootEl_->GetClientWidth() : 0.0f;
        const float rh = rootEl_ ? rootEl_->GetClientHeight() : 0.0f;
        if (geometryChanged() || std::abs(rw - lastRootW_) > 0.5f || std::abs(rh - lastRootH_) > 0.5f) applyGeometry();
    }
    for (auto& item : mounted_)
        if (item.mountedView && (!item.group || !item.group->collapsed)) item.mountedView->update(dt);
    const auto [id, generation] = pendingTransfer_;
    if (std::exchange(pendingTransfer_.first, Lattice::InvalidNodeId) == Lattice::InvalidNodeId) return;
    for (const auto* group : groups_) {
        if (!group) continue;
        const auto found = std::ranges::find_if(
            group->panels, [&](const auto* p) { return p && p->id == id && p->generation == generation; });
        if (found == group->panels.end()) continue;
        for (auto& item : mounted_)
            if (item.mountedPanel == *found && item.mountedView) std::exchange(item.mountedView, nullptr)->unmount();
        try {
            transfer(**found);
        } catch (const std::exception& e) { Lattice::Message::warning("Rgui-dock", "{}", e.what()); }
        return;
    }
}

bool Dock::needsRedraw() const {
    for (const auto& item : mounted_)
        if (item.mountedView && (!item.group || !item.group->collapsed) && item.mountedView->needsRedraw()) return true;
    return false;
}

void Dock::rebuild() {
    if (!container_ || !doc_) return;
    clearLayout();

    rootEl_ = Rgui::mk(*container_, "div", "dock-root");
    if (!rootEl_) return;
    if (!activeGroup_ || std::ranges::find(groups_, activeGroup_) == groups_.end()) {
        activeGroup_ = nullptr;
        for (Group* g : groups_)
            if (g && g->name == "workspace") {
                activeGroup_ = g;
                break;
            }
        if (!activeGroup_)
            for (Group* g : groups_)
                if (g && g->tabs != "title") {
                    activeGroup_ = g;
                    break;
                }
        if (!activeGroup_ && !groups_.empty()) activeGroup_ = groups_.front();
    }
    for (Group* group : groups_)
        if (group) mountGroup(group);
    rebuildHandles();
    applyGeometry();
}

void Dock::mountGroup(Group* group) {
    Rml::Element* groupEl =
        Rgui::mk(*rootEl_, "div", "dock-group dock-edge-" + group->edge + " dock-tabs-" + group->tabs);
    if (group->collapsed) groupEl->SetClass("collapsed", true);
    if (group == activeGroup_) groupEl->SetClass("active-group", true);
    domEvents_.on(groupEl, Rml::EventId::Mousedown, [this, group](Rml::Event&) { onGroupFocus(group); });

    Rml::Element* frameEl = Rgui::mk(*groupEl, "div", "dock-frame");
    Panel* active = group->activePanel();
    if (group->tabs != "none") buildHeader(group, frameEl, active);

    Rml::Element* bodyEl = Rgui::mk(*frameEl, "div", "dock-body");
    Rgui::ViewAPI* view = active ? active->view : nullptr;
    if (view && host_) {
        host_->attachStylesheet(view->stylesheet());
        view->mount(*bodyEl, *host_);
    }
    MountedGroup mg{.group = group,
                    .rootEl = groupEl,
                    .mountedPanel = active,
                    .mountedView = view,
                    .sides = group->sides(),
                    .tabs = group->tabs,
                    .edge = group->edge,
                    .collapsed = group->collapsed};
    for (Panel* p : group->panels) mg.panelLabels.emplace_back(p, p ? std::string(p->label()) : std::string{});
    mounted_.push_back(std::move(mg));
}

void Dock::buildHeader(Group* group, Rml::Element* groupEl, Panel* active) {
    Rml::Element* headerEl = Rgui::mk(*groupEl, "div", "dock-header");
    if (group->tabs == "title" && group->panels.size() <= 1) {
        Rml::Element* titleEl = Rgui::mk(*headerEl, "div", "dock-title", active ? active->label() : group->name);
        domEvents_.on(titleEl, Rml::EventId::Dblclick, [this, group](Rml::Event&) { toggleCollapse(group); });
        if (active) panelMenu(titleEl, *active);
        return;
    }
    Rml::Element* tabsEl = Rgui::mk(*headerEl, "div", "dock-tabs");
    for (Panel* panel : group->panels)
        if (panel) addTab(group, tabsEl, panel, panel == active);
    Rgui::mk(*headerEl, "div", "dock-tabs-void");
}

void Dock::addTab(Group* group, Rml::Element* headerEl, Panel* panel, bool isActive) {
    Rml::Element* tabEl = Rgui::mk(*headerEl, "button", isActive ? "dock-tab active" : "dock-tab");
    Rgui::mk(*tabEl, "span", "dock-tab-ind");
    const std::string label(panel->label());
    tabEl->SetAttribute("title", label);
    const auto icon = panel->view ? panel->view->icon() : std::string_view{};
    const bool iconsOnly = group->tabs == "icons";
    if (!icon.empty() && (iconsOnly || group->tabs == "standard")) {
        const auto source = std::string(icon);
        Rgui::mk(*tabEl, "img", "dock-tab-icon")
            ->SetAttribute("src", icon.contains("://") || icon.starts_with("svg:") ? source : "icon://" + source);
    }
    if (!iconsOnly || icon.empty())
        Rgui::mk(*tabEl, "span", iconsOnly ? "dock-tab-badge" : "dock-tab-label", iconsOnly ? badgeText(label) : label);
    domEvents_.on(tabEl, Rml::EventId::Click,
                  [this, group, name = panel->name](Rml::Event&) { onTabClick(group, name); });
    domEvents_.on(tabEl, Rml::EventId::Dblclick, [this, group](Rml::Event&) { toggleCollapse(group); });
    panelMenu(tabEl, *panel);
}

void Dock::panelMenu(Rml::Element* tab, Panel& panel) {
    if (!transfer) return;
    tab->SetProperty("drag", "clone");
    const auto queueTransfer = [this, id = panel.id, gen = panel.generation] { pendingTransfer_ = {id, gen}; };
    domEvents_.on(tab, Rml::EventId::Dragend, [tab, queueTransfer](Rml::Event&) {
        if (!tab->GetContext()->GetHoverElement()) queueTransfer();
    });
    const auto label = panel.home == Lattice::InvalidNodeId ? "Move to new window" : "Return to workspace";
    domEvents_.on(tab, Rml::EventId::Mouseup, [this, label, queueTransfer](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", -1) != 1) return;
        const std::array items{Rgui::ContextMenuItem{label, {}, queueTransfer}};
        host_->openContextMenu({ev.GetParameter<float>("mouse_x", 0), ev.GetParameter<float>("mouse_y", 0)}, items);
    });
}

void Dock::rebuildHandles() {
    if (!rootEl_ || !doc_) return;
    handleEvents_.clear();
    for (const auto& h : handles_) {
        if (h.dividerEl) rootEl_->RemoveChild(h.dividerEl);
        if (h.element) rootEl_->RemoveChild(h.element);
    }
    for (const auto& c : corners_)
        if (c.element) rootEl_->RemoveChild(c.element);
    handles_.clear();
    corners_.clear();

    const auto splitters = collectSplitters(buildBounds(), DragMode::Line);
    for (size_t i = 0; i < splitters.size(); ++i) addSplitterHandle(i, splitters[i]);
    for (const auto& c : collectCorners(splitters)) addCornerHandle(c);
}

void Dock::addSplitterHandle(size_t idx, const Splitter& sp) {
    Rml::Element* divEl =
        Rgui::mk(*rootEl_, "div", sp.axis == 0 ? "dock-divider dock-divider-v" : "dock-divider dock-divider-h");
    Rml::Element* el =
        Rgui::mk(*rootEl_, "div", sp.axis == 0 ? "dock-splitter dock-splitter-v" : "dock-splitter dock-splitter-h");
    Rgui::mk(*el, "div", "dock-splitter-bar");
    handles_.push_back({divEl, el, sp.axis, sp.pos, sp.start, sp.end});

    handleEvents_.on(el, Rml::EventId::Mousedown, [this, idx, el](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", 0) != 0 || !rootEl_ || idx >= handles_.size()) return;
        const auto& h = handles_[idx];
        const auto bounds = buildBounds();
        const auto cur = collectSplitters(bounds, DragMode::Line);
        size_t match = cur.size();
        for (size_t i = 0; i < cur.size(); ++i) {
            if (cur[i].axis == h.axis && std::abs(cur[i].pos - h.pos) <= BoundaryEps &&
                std::min(cur[i].end, h.end) >= std::max(cur[i].start, h.start) - BoundaryEps) {
                match = i;
                break;
            }
        }
        if (match >= cur.size()) return;
        const DragMode mode = dragModeFromEvent(ev);
        const float atPx = cur[match].axis == 0
                               ? (ev.GetParameter<float>("mouse_y", 0.0f) - rootEl_->GetAbsoluteTop())
                               : (ev.GetParameter<float>("mouse_x", 0.0f) - rootEl_->GetAbsoluteLeft());
        const float span = cur[match].axis == 0 ? rootEl_->GetClientHeight() : rootEl_->GetClientWidth();
        const double at = span > 1.0f ? static_cast<double>(atPx / span) : 0.5 * (cur[match].start + cur[match].end);
        startDrag(mode, el, {buildGrab(bounds, cur, match, at, mode, MinGroupFraction)});
        ev.StopPropagation();
    });
}

void Dock::addCornerHandle(const Corner& c) {
    const size_t cIdx = corners_.size();
    Rml::Element* el = Rgui::mk(*rootEl_, "div", "dock-corner");
    el->SetProperty("left", pct(c.x));
    el->SetProperty("top", pct(c.y));
    corners_.push_back({el, c.x, c.y});
    handleEvents_.on(el, Rml::EventId::Mousedown, [this, cIdx, el](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", 0) != 0 || cIdx >= corners_.size()) return;
        const auto& ch = corners_[cIdx];
        const auto bounds = buildBounds();
        const auto cur = collectSplitters(bounds, DragMode::Line);
        size_t xIdx = cur.size(), yIdx = cur.size();
        for (size_t i = 0; i < cur.size(); ++i) {
            if (cur[i].axis == 0 && std::abs(cur[i].pos - ch.x) <= BoundaryEps && ch.y >= cur[i].start - BoundaryEps &&
                ch.y <= cur[i].end + BoundaryEps)
                xIdx = i;
            if (cur[i].axis == 1 && std::abs(cur[i].pos - ch.y) <= BoundaryEps && ch.x >= cur[i].start - BoundaryEps &&
                ch.x <= cur[i].end + BoundaryEps)
                yIdx = i;
        }
        if (xIdx >= cur.size() || yIdx >= cur.size()) return;
        const DragMode mode = dragModeFromEvent(ev);
        startDrag(mode, el,
                  {buildGrab(bounds, cur, xIdx, ch.y, mode, MinGroupFraction),
                   buildGrab(bounds, cur, yIdx, ch.x, mode, MinGroupFraction)});
        ev.StopPropagation();
    });
}

void Dock::applyGeometry() {
    for (auto& item : mounted_) {
        if (!item.group || !item.rootEl) continue;
        item.sides = item.group->sides();
        item.rootEl->SetProperty("left", pct(item.sides[0]));
        item.rootEl->SetProperty("top", pct(item.sides[1]));
        item.rootEl->SetProperty("width", pct(std::max(0.0, item.sides[2] - item.sides[0])));
        item.rootEl->SetProperty("height", pct(std::max(0.0, item.sides[3] - item.sides[1])));
    }
    const auto sp = collectSplitters(buildBounds(), DragMode::Line);
    const auto corners = collectCorners(sp);
    if (!drag_.active) {
        bool mismatch = sp.size() != handles_.size() || corners.size() != corners_.size();
        for (size_t i = 0; !mismatch && i < sp.size(); ++i)
            if (handles_[i].axis != sp[i].axis) mismatch = true;
        if (mismatch) rebuildHandles();
    }
    const float rw = rootEl_ ? rootEl_->GetClientWidth() : 0.0f;
    const float rh = rootEl_ ? rootEl_->GetClientHeight() : 0.0f;
    lastRootW_ = rw;
    lastRootH_ = rh;
    const bool snapDiv = rw > 1.0f && rh > 1.0f;
    auto px = [](long v) { return std::format("{}px", v); };
    for (size_t i = 0; i < handles_.size() && i < sp.size(); ++i) {
        if (handles_[i].axis != sp[i].axis) continue;
        handles_[i].pos = sp[i].pos;
        handles_[i].start = sp[i].start;
        handles_[i].end = sp[i].end;
        const bool vert = sp[i].axis == 0;
        if (auto* d = handles_[i].dividerEl) {
            if (snapDiv) {
                const float spanP = vert ? rw : rh, spanA = vert ? rh : rw;
                const long p0 = std::lround(sp[i].pos * spanP), a0 = std::lround(sp[i].start * spanA),
                           a1 = std::lround(sp[i].end * spanA);
                d->SetProperty(vert ? "left" : "top", px(p0));
                d->SetProperty(vert ? "top" : "left", px(a0));
                d->SetProperty(vert ? "height" : "width", px(std::max(0l, a1 - a0)));
            } else {
                d->SetProperty(vert ? "left" : "top", pct(sp[i].pos));
                d->SetProperty(vert ? "top" : "left", pct(sp[i].start));
                d->SetProperty(vert ? "height" : "width", pct(sp[i].end - sp[i].start));
            }
        }
        if (auto* el = handles_[i].element) {
            el->SetProperty(vert ? "left" : "top", pct(sp[i].pos));
            el->SetProperty(vert ? "top" : "left", pct(sp[i].start));
            el->SetProperty(vert ? "height" : "width", pct(sp[i].end - sp[i].start));
        }
    }
    for (size_t i = 0; i < corners_.size() && i < corners.size(); ++i) {
        corners_[i].x = corners[i].x;
        corners_[i].y = corners[i].y;
        corners_[i].element->SetProperty("left", pct(corners[i].x));
        corners_[i].element->SetProperty("top", pct(corners[i].y));
    }
}

std::vector<GroupBounds> Dock::buildBounds() const {
    std::vector<GroupBounds> bounds;
    bounds.reserve(groups_.size());
    const size_t limit = exports_.exists() ? static_cast<size_t>(exports_.size()) + 1 : 0;
    auto rootOf = [&](Lattice::ExportId id) {
        Lattice::ExportId cur = id;
        for (size_t hop = 0; hop < limit; ++hop) {
            const auto* ln = exports_.link(cur);
            if (!ln || ln->target == Lattice::InvalidExportId || ln->target == cur) break;
            cur = ln->target;
        }
        return cur;
    };

    std::unordered_map<Lattice::ExportId, int> rootCount, rootToClass;
    if (exports_.exists())
        for (const Group* g : groups_)
            if (g)
                for (int s = 0; s < 4; ++s)
                    if (g->sideExports[s] != Lattice::InvalidExportId) ++rootCount[rootOf(g->sideExports[s])];

    int nextClass = 0;
    for (const Group* g : groups_) {
        GroupBounds gb{.sides = g ? g->sides() : std::array<double, 4>{0, 0, 1, 1},
                       .collapsedAxis = (g && g->collapsed) ? g->edgeAxis() : -1};
        if (g && exports_.exists())
            for (int s = 0; s < 4; ++s) {
                if (g->sideExports[s] == Lattice::InvalidExportId) continue;
                const auto root = rootOf(g->sideExports[s]);
                if (rootCount[root] < 2) continue;
                auto [it, ins] = rootToClass.emplace(root, nextClass);
                if (ins) ++nextClass;
                gb.linkGroup[s] = it->second;
            }
        bounds.push_back(gb);
    }
    return bounds;
}

void Dock::commitDrag(const DragResult& result) {
    auto writeSide = [&](SideRef ref, double val, bool forceSet) {
        if (ref.first >= groups_.size() || !groups_[ref.first]) return;
        Group* g = groups_[ref.first];
        const Lattice::ExportId id = g->sideExports[ref.second];
        if (!exports_.exists() || id == Lattice::InvalidExportId)
            g->setSide(ref.second, val);
        else if (forceSet || exports_.link(id) == nullptr)
            (void)exports_.set(exports_.resolveExport(id), Lattice::Value{val});
    };
    for (const auto& d : result.detached)
        if (d.first < groups_.size() && groups_[d.first]) writeSide(d, groups_[d.first]->sides()[d.second], true);

    std::unordered_set<Lattice::ExportId> movedIds;
    const size_t limit = exports_.exists() ? static_cast<size_t>(exports_.size()) + 1 : 0;
    if (exports_.exists())
        for (const auto& m : result.moved)
            if (m.first < groups_.size() && groups_[m.first]) movedIds.insert(groups_[m.first]->sideExports[m.second]);

    for (const auto& m : result.moved) {
        if (m.first >= groups_.size() || !groups_[m.first]) continue;
        const auto id = groups_[m.first]->sideExports[m.second];
        bool rootMoved = false;
        if (exports_.exists() && id != Lattice::InvalidExportId && exports_.link(id)) {
            Lattice::ExportId cur = id;
            for (size_t hop = 0; hop < limit; ++hop) {
                const auto* ln = exports_.link(cur);
                if (!ln || ln->target == Lattice::InvalidExportId || ln->target == cur) break;
                cur = ln->target;
                if (movedIds.contains(cur)) {
                    rootMoved = true;
                    break;
                }
            }
        }
        writeSide(m, result.appliedPos, !rootMoved);
    }
}

bool Dock::toggleCollapse(Group* group) {
    if (!group) return false;
    const bool next = !group->collapsed;
    if (exports_.exists() && group->collapsedExport != Lattice::InvalidExportId)
        (void)exports_.set(exports_.resolveExport(group->collapsedExport), Lattice::Value{next});
    else { group->collapsed = next; }
    applyCollapseTransition(group, next);
    for (auto& m : mounted_)
        if (m.group == group) {
            m.collapsed = next;
            if (m.rootEl) m.rootEl->SetClass("collapsed", next);
        }
    return true;
}

void Dock::applyCollapseTransition(Group* group, bool collapse) {
    if (!group) return;
    const auto it = std::ranges::find(groups_, group);
    if (it == groups_.end()) return;
    const size_t idx = static_cast<size_t>(it - groups_.begin());
    const int ax = group->edgeAxis();
    const bool trail = group->trailingEdge();
    const float spanPx = rootEl_ ? (ax == 0 ? rootEl_->GetClientWidth() : rootEl_->GetClientHeight()) : 0.0f;
    const double strip = spanPx > 1.0f ? std::clamp(HeaderStripPx / double(spanPx), 0.01, 0.25) : 0.05;
    const auto s = group->sides();
    if (collapse) group->expandedSpan = std::max(MinGroupFraction, s[ax + 2] - s[ax]);

    int side = (!collapse && group->collapsedSide >= 0) ? group->collapsedSide : (trail ? ax : ax + 2);
    if (collapse && (trail ? s[ax] <= BoundaryEps : s[ax + 2] >= 1.0 - BoundaryEps)) side = trail ? ax + 2 : ax;
    group->collapsedSide = side;
    const double targetSpan = collapse ? strip : std::max(MinGroupFraction, group->expandedSpan);
    const double raw = (side >= 2) ? s[ax] + targetSpan : s[ax + 2] - targetSpan;

    auto bounds = buildBounds();
    bounds[idx].collapsedAxis = -1;
    const auto sp = collectSplitters(bounds, DragMode::Line);
    for (size_t i = 0; i < sp.size(); ++i) {
        const bool match =
            std::ranges::any_of(sp[i].edges, [&](SideRef r) { return r.first == idx && r.second == side; });
        if (sp[i].axis == ax && std::abs(sp[i].pos - s[side]) <= BoundaryEps && match) {
            const auto grab = buildGrab(bounds, sp, i, 0.5 * (sp[i].start + sp[i].end), DragMode::Line,
                                        collapse ? strip : MinGroupFraction);
            commitDrag(applyDrag(bounds, grab, raw, DragMode::Line));
            applyGeometry();
            return;
        }
    }
    group->setSide(side, std::clamp(raw, 0.0, 1.0));
    applyGeometry();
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
    else { group->active = panelName; }
}

void Dock::startDrag(DragMode mode, Rml::Element* el, std::vector<Splitter> grabs) {
    drag_ = {.active = !grabs.empty(),
             .mode = mode,
             .baseBounds = buildBounds(),
             .grabs = std::move(grabs),
             .lastPos = {},
             .handleEl = el};
    for (size_t i = 0; i < drag_.grabs.size() && i < 2; ++i) drag_.lastPos[i] = drag_.grabs[i].pos;
    if (drag_.handleEl) drag_.handleEl->SetClass("dragging", true);
    if (rootEl_ && drag_.grabs.size() == 1)
        rootEl_->SetClass(drag_.grabs[0].axis == 0 ? "dragging-v" : "dragging-h", true);
}

void Dock::onPointerMove(float mouseX, float mouseY) {
    if (!drag_.active || !rootEl_) return;
    auto bounds = drag_.baseBounds;
    for (size_t i = 0; i < drag_.grabs.size(); ++i) {
        const auto& gr = drag_.grabs[i];
        const float orig = gr.axis == 0 ? rootEl_->GetAbsoluteLeft() : rootEl_->GetAbsoluteTop();
        const float span = gr.axis == 0 ? rootEl_->GetClientWidth() : rootEl_->GetClientHeight();
        if (span <= 1.0f) continue;
        const double raw = static_cast<double>((gr.axis == 0 ? mouseX : mouseY) - orig) / double(span);
        const auto res = applyDrag(bounds, gr, raw, drag_.mode);
        if (i < 2) drag_.lastPos[i] = res.appliedPos;
        commitDrag(res);
        for (const auto& m : res.moved) bounds[m.first].sides[m.second] = res.appliedPos;
    }
    applyGeometry();
}

void Dock::linkSnappedEdges(const Splitter& grab, double snapped) {
    for (const auto& m : grab.edges) {
        if (m.first >= groups_.size() || !groups_[m.first]) continue;
        const auto id = groups_[m.first]->sideExports[m.second];
        if (id == Lattice::InvalidExportId || exports_.link(id)) continue;
        const int opp = m.second >= 2 ? grab.axis : grab.axis + 2;
        for (size_t ng = 0; ng < groups_.size(); ++ng) {
            if (ng == m.first || !groups_[ng] || groups_[ng]->nodePath.empty()) continue;
            const auto oppId = groups_[ng]->sideExports[opp];
            if (oppId == id) continue;
            bool wouldCycle = false;
            Lattice::ExportId cur = oppId;
            for (size_t hop = 0; cur != Lattice::InvalidExportId && hop <= static_cast<size_t>(exports_.size());
                 ++hop) {
                const auto* ln = exports_.link(cur);
                if (!ln) break;
                if (ln->target == id) {
                    wouldCycle = true;
                    break;
                }
                cur = ln->target;
            }
            if (wouldCycle) continue;
            const auto ns = groups_[ng]->sides();
            if (std::abs(ns[opp] - snapped) <= BoundaryEps &&
                std::min(ns[3 - grab.axis], grab.end) > std::max(ns[1 - grab.axis], grab.start) + BoundaryEps) {
                (void)exports_.link(id, groups_[ng]->nodePath + "/" + std::string(GroupSides[opp]));
                break;
            }
        }
    }
}

void Dock::onPointerUp() {
    if (!drag_.active) return;
    if (rootEl_) {
        auto bounds = drag_.baseBounds;
        for (size_t i = 0; i < drag_.grabs.size(); ++i) {
            const auto& gr = drag_.grabs[i];
            const float span = gr.axis == 0 ? rootEl_->GetClientWidth() : rootEl_->GetClientHeight();
            const double reach = span > 1.0f ? snapPx / double(span) : 0.0;
            const double cur = i < 2 ? drag_.lastPos[i] : gr.pos;
            const double snapped = snapPosition(bounds, gr, cur, reach, drag_.mode, gr.pos);
            if (std::abs(snapped - cur) > 1e-6) {
                const auto res = applyDrag(bounds, gr, snapped, drag_.mode);
                commitDrag(res);
                for (const auto& m : res.moved) bounds[m.first].sides[m.second] = res.appliedPos;
            }
            if (drag_.mode != DragMode::Tear && exports_.exists()) linkSnappedEdges(gr, snapped);
        }
        rebuildHandles();
        applyGeometry();
        rootEl_->SetClass("dragging-v", false);
        rootEl_->SetClass("dragging-h", false);
    }
    if (drag_.handleEl) drag_.handleEl->SetClass("dragging", false);
    drag_ = {};
}

} // namespace RguiDock
