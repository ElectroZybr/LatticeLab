#include "Dock.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <unordered_map>
#include <unordered_set>

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>

namespace RguiDock {
namespace {

constexpr double MinGroupFraction = 0.08;
constexpr double HeaderStripPx = 30.0;

std::string pct(double ratio) { return std::format("{:.4f}%", std::clamp(ratio, 0.0, 1.0) * 100.0); }

std::string upperAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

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

Dock::Dock(ExportsView exports) : exports_(exports) {}
Dock::~Dock() { unmount(); }

std::filesystem::path Dock::stylesheet() const {
    return Rgui::resolvePackageConfig("rgui-dock", "rgui-dock", RGUI_DOCK_CONFIG, "dock.css");
}

void Dock::setGroups(std::vector<Group*> groups) {
    groups_ = std::move(groups);
    forceRebuild_ = true;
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
    forceRebuild_ = true;
    rebuild();
}

void Dock::unmount() {
    drag_ = {};
    handleEvents_.clear();
    domEvents_.clear();
    docEvents_.clear();
    for (auto& item : mounted_) {
        if (item.mountedView) item.mountedView->unmount();
        item.mountedView = nullptr;
    }
    mounted_.clear();
    handles_.clear();
    corners_.clear();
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
        if (geometryChanged()) applyGeometry();
    }
    for (auto& item : mounted_)
        if (item.mountedView && (!item.group || !item.group->collapsed)) item.mountedView->update(dt);
}

void Dock::rebuild() {
    if (!container_ || !doc_) return;
    drag_ = {};
    handleEvents_.clear();
    domEvents_.clear();
    for (auto& item : mounted_)
        if (item.mountedView) item.mountedView->unmount();
    mounted_.clear();
    handles_.clear();
    corners_.clear();
    container_->SetInnerRML("");

    auto rootPtr = doc_->CreateElement("div");
    rootPtr->SetClass("dock-root", true);
    rootEl_ = container_->AppendChild(std::move(rootPtr));
    if (!activeGroup_ || std::ranges::find(groups_, activeGroup_) == groups_.end()) {
        activeGroup_ = nullptr;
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
    forceRebuild_ = false;
}

void Dock::mountGroup(Group* group) {
    auto groupPtr = doc_->CreateElement("div");
    groupPtr->SetClass("dock-group", true);
    groupPtr->SetClass("dock-edge-" + group->edge, true);
    groupPtr->SetClass("dock-tabs-" + group->tabs, true);
    if (group->collapsed) groupPtr->SetClass("collapsed", true);
    if (group == activeGroup_) groupPtr->SetClass("active-group", true);
    Rml::Element* groupEl = rootEl_->AppendChild(std::move(groupPtr));
    domEvents_.on(groupEl, Rml::EventId::Mousedown, [this, group](Rml::Event&) { onGroupFocus(group); });

    Panel* active = group->activePanel();
    if (group->tabs != "none") buildHeader(group, groupEl, active);

    auto bodyPtr = doc_->CreateElement("div");
    bodyPtr->SetClass("dock-body", true);
    Rml::Element* bodyEl = groupEl->AppendChild(std::move(bodyPtr));
    Rgui::ViewAPI* view = active ? active->view : nullptr;
    if (view && host_) {
        host_->attachStylesheet(view->stylesheet());
        view->mount(*bodyEl, *host_);
    }
    MountedGroup mg{.group = group,
                    .rootEl = groupEl,
                    .bodyEl = bodyEl,
                    .mountedPanel = active,
                    .mountedView = view,
                    .sides = group->sides(),
                    .active = group->active,
                    .tabs = group->tabs,
                    .edge = group->edge,
                    .collapsed = group->collapsed};
    for (Panel* p : group->panels) mg.panelLabels.emplace_back(p, p ? std::string(p->label()) : std::string{});
    mounted_.push_back(std::move(mg));
}

void Dock::buildHeader(Group* group, Rml::Element* groupEl, Panel* active) {
    auto headerPtr = doc_->CreateElement("div");
    headerPtr->SetClass("dock-header", true);
    Rml::Element* headerEl = groupEl->AppendChild(std::move(headerPtr));
    if (group->tabs == "title" && group->panels.size() <= 1) {
        auto titlePtr = doc_->CreateElement("div");
        titlePtr->SetClass("dock-title", true);
        titlePtr->SetInnerRML(upperAscii(active ? active->label() : std::string_view(group->name)));
        Rml::Element* titleEl = headerEl->AppendChild(std::move(titlePtr));
        domEvents_.on(titleEl, Rml::EventId::Dblclick, [this, group](Rml::Event&) { toggleCollapse(group); });
        return;
    }
    for (Panel* panel : group->panels)
        if (panel) addTab(group, headerEl, panel, panel == active);
}

void Dock::addTab(Group* group, Rml::Element* headerEl, Panel* panel, bool isActive) {
    auto tabPtr = doc_->CreateElement("button");
    tabPtr->SetClass("dock-tab", true);
    if (isActive) tabPtr->SetClass("active", true);
    const std::string label(panel->label());
    tabPtr->SetAttribute("title", label);
    if (group->tabs == "icons") {
        const auto icon = panel->view ? panel->view->icon() : std::string_view{};
        auto child = doc_->CreateElement(icon.empty() ? "span" : "img");
        child->SetClass(icon.empty() ? "dock-tab-badge" : "dock-tab-icon", true);
        if (icon.empty())
            child->SetInnerRML(badgeText(label));
        else
            child->SetAttribute("src", std::string(icon));
        tabPtr->AppendChild(std::move(child));
    } else {
        tabPtr->SetInnerRML(group->tabs == "title" ? upperAscii(label) : label);
    }
    Rml::Element* tabEl = headerEl->AppendChild(std::move(tabPtr));
    std::string name = panel->name;
    domEvents_.on(tabEl, Rml::EventId::Click, [this, group, name](Rml::Event&) { onTabClick(group, name); });
    domEvents_.on(tabEl, Rml::EventId::Dblclick, [this, group](Rml::Event&) { toggleCollapse(group); });
}

void Dock::rebuildHandles() {
    if (!rootEl_ || !doc_) return;
    handleEvents_.clear();
    for (const auto& h : handles_) {
        if (h.dividerEl) rootEl_->RemoveChild(h.dividerEl);
        if (h.element) rootEl_->RemoveChild(h.element);
    }
    for (Rml::Element* c : corners_)
        if (c) rootEl_->RemoveChild(c);
    handles_.clear();
    corners_.clear();

    const auto splitters = collectSplitters(buildBounds(), DragMode::Line);
    for (size_t i = 0; i < splitters.size(); ++i) addSplitterHandle(i, splitters[i]);
    for (const auto& c : collectCorners(splitters)) addCornerHandle(c);
}

void Dock::addSplitterHandle(size_t idx, const Splitter& sp) {
    auto divPtr = doc_->CreateElement("div");
    divPtr->SetClass("dock-divider", true);
    divPtr->SetClass(sp.axis == 0 ? "dock-divider-v" : "dock-divider-h", true);
    Rml::Element* divEl = rootEl_->AppendChild(std::move(divPtr));

    auto elPtr = doc_->CreateElement("div");
    elPtr->SetClass("dock-splitter", true);
    elPtr->SetClass(sp.axis == 0 ? "dock-splitter-v" : "dock-splitter-h", true);
    auto bar = doc_->CreateElement("div");
    bar->SetClass("dock-splitter-bar", true);
    elPtr->AppendChild(std::move(bar));
    Rml::Element* el = rootEl_->AppendChild(std::move(elPtr));
    handles_.push_back({sp.axis, sp.pos, sp.start, sp.end, divEl, el});

    handleEvents_.on(el, Rml::EventId::Mousedown, [this, idx, el](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", 0) != 0 || !rootEl_) return;
        const auto bounds = buildBounds();
        const auto cur = collectSplitters(bounds, DragMode::Line);
        if (idx >= cur.size()) return;
        const DragMode mode = dragModeFromEvent(ev);
        const float atPx = cur[idx].axis == 0 ? (ev.GetParameter<float>("mouse_y", 0.0f) - rootEl_->GetAbsoluteTop())
                                              : (ev.GetParameter<float>("mouse_x", 0.0f) - rootEl_->GetAbsoluteLeft());
        const float span = cur[idx].axis == 0 ? rootEl_->GetClientHeight() : rootEl_->GetClientWidth();
        const double at = span > 1.0f ? static_cast<double>(atPx / span) : 0.5 * (cur[idx].start + cur[idx].end);
        startDrag(mode, el, {buildGrab(bounds, cur, idx, at, mode, MinGroupFraction)});
        ev.StopPropagation();
    });
}

void Dock::addCornerHandle(const Corner& c) {
    auto cPtr = doc_->CreateElement("div");
    cPtr->SetClass("dock-corner", true);
    cPtr->SetProperty("left", pct(c.x));
    cPtr->SetProperty("top", pct(c.y));
    Rml::Element* el = rootEl_->AppendChild(std::move(cPtr));
    corners_.push_back(el);
    handleEvents_.on(el, Rml::EventId::Mousedown, [this, c, el](Rml::Event& ev) {
        if (ev.GetParameter<int>("button", 0) != 0) return;
        const auto bounds = buildBounds();
        const auto cur = collectSplitters(bounds, DragMode::Line);
        if (c.xIndex >= cur.size() || c.yIndex >= cur.size()) return;
        const DragMode mode = dragModeFromEvent(ev);
        startDrag(mode, el,
                  {buildGrab(bounds, cur, c.xIndex, c.y, mode, MinGroupFraction),
                   buildGrab(bounds, cur, c.yIndex, c.x, mode, MinGroupFraction)});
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
    for (size_t i = 0; i < handles_.size() && i < sp.size(); ++i) {
        handles_[i].position = sp[i].pos;
        handles_[i].start = sp[i].start;
        handles_[i].end = sp[i].end;
        auto place = [&](Rml::Element* el) {
            if (!el) return;
            el->SetProperty(sp[i].axis == 0 ? "left" : "top", pct(sp[i].pos));
            el->SetProperty(sp[i].axis == 0 ? "top" : "left", pct(sp[i].start));
            el->SetProperty(sp[i].axis == 0 ? "height" : "width", pct(sp[i].end - sp[i].start));
        };
        place(handles_[i].dividerEl);
        place(handles_[i].element);
    }
    const auto corners = collectCorners(sp);
    for (size_t i = 0; i < corners_.size() && i < corners.size(); ++i) {
        corners_[i]->SetProperty("left", pct(corners[i].x));
        corners_[i]->SetProperty("top", pct(corners[i].y));
    }
}

std::vector<GroupBounds> Dock::buildBounds() const {
    std::vector<GroupBounds> bounds;
    bounds.reserve(groups_.size());
    std::unordered_map<Lattice::ExportId, int> rootToClass;
    int nextClass = 0;
    const size_t limit = exports_.exists() ? static_cast<size_t>(exports_.size()) + 1 : 0;

    auto classOf = [&](Lattice::ExportId id) -> int {
        Lattice::ExportId cur = id;
        for (size_t hop = 0; hop < limit; ++hop) {
            const auto* ln = exports_.link(cur);
            if (!ln || ln->target == Lattice::InvalidExportId || ln->target == cur) break;
            cur = ln->target;
        }
        auto [it, ins] = rootToClass.emplace(cur, nextClass);
        if (ins) ++nextClass;
        return it->second;
    };
    for (const Group* g : groups_) {
        GroupBounds gb{.sides = g ? g->sides() : std::array<double, 4>{0, 0, 1, 1},
                       .collapsedAxis = (g && g->collapsed) ? g->edgeAxis() : -1};
        if (g && exports_.exists())
            for (int s = 0; s < 4; ++s)
                if (g->sideExports[s] != Lattice::InvalidExportId) gb.linkGroup[s] = classOf(g->sideExports[s]);
        bounds.push_back(gb);
    }
    return bounds;
}

void Dock::commitDrag(const DragResult& result) {
    auto writeSide = [&](SideRef ref, double val, bool forceSet) {
        if (ref.first >= groups_.size() || !groups_[ref.first]) return;
        Group* g = groups_[ref.first];
        const Lattice::ExportId id = g->sideExports[ref.second];
        if (exports_.exists() && id != Lattice::InvalidExportId) {
            if (!forceSet && exports_.link(id) != nullptr) return;
            (void)exports_.set(exports_.resolveExport(id), Lattice::Value{val});
        } else {
            g->setSide(ref.second, val);
            ++g->version;
        }
    };
    for (const auto& d : result.detached)
        if (d.first < groups_.size() && groups_[d.first]) writeSide(d, groups_[d.first]->sides()[d.second], true);

    std::unordered_set<Lattice::ExportId> movedIds;
    if (exports_.exists())
        for (const auto& m : result.moved)
            if (m.first < groups_.size() && groups_[m.first]) movedIds.insert(groups_[m.first]->sideExports[m.second]);

    for (const auto& m : result.moved) {
        if (m.first >= groups_.size() || !groups_[m.first]) continue;
        const auto id = groups_[m.first]->sideExports[m.second];
        const auto* ln = (exports_.exists() && id != Lattice::InvalidExportId) ? exports_.link(id) : nullptr;
        const bool rootMoved = ln && movedIds.contains(ln->target);
        writeSide(m, result.appliedPos, !rootMoved);
    }
}

bool Dock::toggleCollapse(Group* group) {
    if (!group) return false;
    const bool next = !group->collapsed;
    if (exports_.exists() && group->collapsedExport != Lattice::InvalidExportId)
        (void)exports_.set(exports_.resolveExport(group->collapsedExport), Lattice::Value{next});
    else {
        group->collapsed = next;
        ++group->version;
    }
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
    ++group->version;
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
    else {
        group->active = panelName;
        ++group->version;
    }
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
        const auto sp = collectSplitters(buildBounds(), DragMode::Line);
        if (sp.size() != handles_.size() || collectCorners(sp).size() != corners_.size()) rebuildHandles();
        applyGeometry();
        rootEl_->SetClass("dragging-v", false);
        rootEl_->SetClass("dragging-h", false);
    }
    if (drag_.handleEl) drag_.handleEl->SetClass("dragging", false);
    drag_ = {};
}

} // namespace RguiDock
