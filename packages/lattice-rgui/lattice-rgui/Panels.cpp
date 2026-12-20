#include "Panels.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <optional>
#include <queue>
#include <span>
#include <unordered_set>
#include <variant>

#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Event.h>
#include <rgui/Dom.hpp>

namespace LatticeRgui {
namespace {

Lattice::ExportId findSelectedExport(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root) {
    if (!tree || !exports) return Lattice::InvalidExportId;
    for (auto ch : tree.children(root))
        if (tree.info(ch).type == "Rgui") return exports.find(ch, "selected");
    return Lattice::InvalidExportId;
}

Lattice::NodeId findSerializer(Lattice::TreeView tree, Lattice::NodeId root) {
    if (!tree || root == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
    for (auto ch : tree.children(root)) {
        if (tree.info(ch).type == "Serializer") return ch;
        for (auto sc : tree.children(ch))
            if (tree.info(sc).type == "Serializer") return sc;
    }
    return Lattice::InvalidNodeId;
}

std::optional<Lattice::Value> invokeAction(Lattice::ExportsView ex, Lattice::NodeId n, std::string_view act,
                                           std::span<const Lattice::Value> args = {}) {
    const auto id = n != Lattice::InvalidNodeId ? ex.find(n, act) : Lattice::InvalidExportId;
    if (id == Lattice::InvalidExportId) return std::nullopt;
    Lattice::ActionContext ctx{n};
    try {
        ex.invoke(id, ctx, args);
    } catch (...) { return std::nullopt; }
    if (!ctx.output().empty() && std::holds_alternative<Lattice::Value>(ctx.output()[0]))
        return std::get<Lattice::Value>(ctx.output()[0]);
    return std::nullopt;
}

std::unordered_set<Lattice::ExportId> overriddenParams(Lattice::ExportsView exports, Lattice::NodeId ser) {
    std::unordered_set<Lattice::ExportId> out;
    const auto v = invokeAction(exports, ser, "overrides");
    if (!v || !v->is<Lattice::ObjectPtr>() || !v->get<Lattice::ObjectPtr>()) return out;
    const auto it = v->get<Lattice::ObjectPtr>()->find("params");
    if (it == v->get<Lattice::ObjectPtr>()->end() || !it->second.is<Lattice::ObjectPtr>() ||
        !it->second.get<Lattice::ObjectPtr>())
        return out;
    for (const auto& [k, _] : *it->second.get<Lattice::ObjectPtr>()) {
        Lattice::ExportId eid{};
        if (std::from_chars(k.data(), k.data() + k.size(), eid).ec == std::errc{}) out.insert(eid);
    }
    return out;
}

std::string selectedPath(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root) {
    const auto id = findSelectedExport(tree, exports, root);
    if (id != Lattice::InvalidExportId)
        if (auto v = exports.value(id); v && v->is<std::string>()) return v->get<std::string>();
    return {};
}

Lattice::ExportId findChangesExport(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root) {
    const auto ser = findSerializer(tree, root);
    return ser != Lattice::InvalidNodeId ? exports.find(ser, "changes") : Lattice::InvalidExportId;
}

int64_t readChanges(Lattice::ExportsView exports, Lattice::ExportId cid) {
    if (cid != Lattice::InvalidExportId)
        if (auto v = exports.value(cid); v && v->is<int64_t>()) return v->get<int64_t>();
    return -1;
}

} // namespace

std::filesystem::path latticeStylesheet() {
    return Rgui::resolvePackageConfig("lattice-rgui", "lattice-rgui", LATTICE_RGUI_CONFIG, "lattice.css");
}

void TreePanel::applySelectedClass(const std::string& path) {
    if (path == lastSelected_) return;
    if (const auto it = rowEls_.find(lastSelected_); it != rowEls_.end() && it->second)
        it->second->SetClass("selected", false);
    lastSelected_ = path;
    if (const auto it = rowEls_.find(lastSelected_); it != rowEls_.end() && it->second)
        it->second->SetClass("selected", true);
}

void TreePanel::selectPath(const std::string& path) {
    if (const auto id = findSelectedExport(tree_, exports_, root_); id != Lattice::InvalidExportId)
        (void)exports_.set(exports_.resolveExport(id), Lattice::Value{path});
    selDirty_ = false;
    applySelectedClass(path);
    if (host_) host_->requestRedraw();
}

void TreePanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    mountBase(container, host);
    auto* wrap = Rgui::mk(*container_, "div", "lt-panel");
    if (!wrap) return;
    auto* search = Rgui::mk(*wrap, "div", "lt-search-box");
    Rgui::mk(*search, "img", "lt-search-icon")->SetAttribute("src", "icon://search");
    auto* inp = Rgui::mk(*search, "input", "rgui-input lt-search");
    inp->SetAttribute("type", "text");
    inp->SetAttribute("placeholder", "Search...");
    events_.on(inp, Rml::EventId::Focus, [bo = search->GetObserverPtr()](Rml::Event&) {
        if (bo) bo->SetClass("focused", true);
    });
    events_.on(inp, Rml::EventId::Blur, [bo = search->GetObserverPtr()](Rml::Event&) {
        if (bo) bo->SetClass("focused", false);
    });
    events_.on(inp, Rml::EventId::Change, [this, obs = inp->GetObserverPtr()](Rml::Event&) {
        if (auto* f = dynamic_cast<Rml::ElementFormControlInput*>(obs.get()))
            filter_ = Rgui::lowerAscii(f->GetValue()), rebuild();
    });
    listEl_ = Rgui::mk(*wrap, "div", "lt-scroll");
    selExport_ = findSelectedExport(tree_, exports_, root_);
    if (tree_) buildObs_ = tree_.observeBuilds([this] { treeDirty_ = true; });
    if (exports_.exists())
        paramObs_ = exports_.observeParameters([this](Lattice::ExportId id, Lattice::ParamChange) {
            if (id == selExport_) selDirty_ = true;
        });
    lastSelected_ = selectedPath(tree_, exports_, root_);
    rebuild();
}

void TreePanel::unmount() {
    if (paramObs_ && exports_.exists()) exports_.unobserveParameters(paramObs_);
    if (buildObs_ && tree_) tree_.unobserveBuilds(buildObs_);
    paramObs_ = buildObs_ = 0;
    selExport_ = Lattice::InvalidExportId;
    treeDirty_ = selDirty_ = false;
    rowEls_.clear(), rowEvents_.clear(), listEl_ = nullptr, LatticePanelBase::unmount();
}

void TreePanel::update(float dt) {
    if (!container_ || !tree_) return;
    if (treeDirty_) {
        treeDirty_ = selDirty_ = false;
        selExport_ = findSelectedExport(tree_, exports_, root_);
        lastSelected_ = selectedPath(tree_, exports_, root_);
        return rebuild();
    }
    if (selDirty_) {
        selDirty_ = false;
        applySelectedClass(selectedPath(tree_, exports_, root_));
        if (host_) host_->requestRedraw();
        return;
    }
    if ((pollAccum_ += dt) < 0.25f) return;
    pollAccum_ = 0.0f;
    const auto sel = selectedPath(tree_, exports_, root_);
    size_t count = 0;
    for (const auto& _ : tree_.subtree(root_)) ++count;
    if (count != lastNodeCount_) {
        lastSelected_ = sel;
        rebuild();
    } else if (sel != lastSelected_) {
        applySelectedClass(sel);
        if (host_) host_->requestRedraw();
    }
}

void TreePanel::rebuild() {
    if (!listEl_ || !tree_) return;
    rowEls_.clear();
    rowEvents_.clear();
    listEl_->SetInnerRML("");
    lastNodeCount_ = 0;
    for (const auto& _ : tree_.subtree(root_)) ++lastNodeCount_;
    auto addRow = [&](Lattice::NodeId node, size_t depth, std::span<const unsigned char> guides, bool hasKids,
                      bool isExp, bool isLast, bool drawTree) {
        const auto info = tree_.info(node);
        const auto path = tree_.path(node), label = tree_.label(node);
        auto* row = Rgui::mk(*listEl_, "div", path == lastSelected_ ? "lt-tree-row selected" : "lt-tree-row");
        rowEls_[path] = row;
        if (drawTree && depth > 0) {
            for (unsigned char cont : guides)
                if (auto* g = Rgui::mk(*row, "span", "lt-tree-guide"); cont) Rgui::mk(*g, "span", "lt-g-v");
            auto* elb = Rgui::mk(*row, "span", "lt-tree-guide");
            Rgui::mk(*elb, "span", isLast ? "lt-g-v last" : "lt-g-v");
            Rgui::mk(*elb, "span", "lt-g-h");
        }
        auto* tw = Rgui::mk(*row, "span", "lt-tree-twisty");
        if (drawTree && hasKids) {
            Rgui::mk(*tw, "img", "lt-tree-chev")
                ->SetAttribute("src", isExp ? "icon://chevron-down" : "icon://chevron-right");
            if (isExp) Rgui::mk(*tw, "span", "lt-g-stem");
            rowEvents_.on(tw, Rml::EventId::Click, [this, node, isExp](Rml::Event& ev) {
                ev.StopPropagation(), expanded_[node] = !isExp, rebuild();
            });
        }
        auto* lbl = Rgui::mk(*row, "span", "lt-tree-label");
        if (!info.type.empty() && !info.name.empty() && info.type != info.name)
            Rgui::mk(*lbl, "span", "lt-type", info.type), Rgui::mk(*lbl, "span", "lt-name", ":" + info.name);
        else
            Rgui::mk(*lbl, "span", "lt-type", !info.name.empty() ? info.name : label);
        rowEvents_.on(row, Rml::EventId::Click, [this, path](Rml::Event&) { selectPath(path); });
        if (drawTree && hasKids)
            rowEvents_.on(row, Rml::EventId::Dblclick,
                          [this, node, isExp](Rml::Event&) { expanded_[node] = !isExp, rebuild(); });
    };
    if (!filter_.empty()) {
        for (const auto& [node, depth] : tree_.subtree(root_)) {
            if (tree_.info(node).state != Lattice::NodeState::Active) continue;
            const auto path = tree_.path(node), label = tree_.label(node);
            if (Rgui::lowerAscii(label).contains(filter_) || Rgui::lowerAscii(path).contains(filter_))
                addRow(node, depth, {}, false, false, false, false);
        }
        if (host_) host_->requestRedraw();
        return;
    }
    std::vector<unsigned char> guides;
    auto visit = [&](auto& self, Lattice::NodeId node, size_t depth, bool isLast) -> void {
        if (tree_.info(node).state != Lattice::NodeState::Active) return;
        std::vector<Lattice::NodeId> kids;
        for (auto ch : tree_.children(node))
            if (tree_.info(ch).state == Lattice::NodeState::Active) kids.push_back(ch);
        const bool hasKids = !kids.empty();
        const auto expIt = expanded_.find(node);
        const bool isExp = hasKids && (expIt != expanded_.end() ? expIt->second : (depth == 0));
        addRow(node, depth, guides, hasKids, isExp, isLast, true);
        if (!isExp) return;
        if (depth > 0) guides.push_back(!isLast);
        for (size_t i = 0; i < kids.size(); ++i) self(self, kids[i], depth + 1, i + 1 == kids.size());
        if (depth > 0) guides.pop_back();
    };
    visit(visit, root_, 0, true);
    if (host_) host_->requestRedraw();
}

Lattice::NodeId InspectorPanel::resolveSelected() const {
    const std::string target = selectedPath(tree_, exports_, root_);
    if (!target.empty())
        for (const auto& [node, _] : tree_.subtree(root_))
            if (tree_.path(node) == target) return node;
    return Lattice::InvalidNodeId;
}

void InspectorPanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    mountBase(container, host);
    selExport_ = findSelectedExport(tree_, exports_, root_);
    changesExport_ = findChangesExport(tree_, exports_, root_);
    if (tree_) buildObs_ = tree_.observeBuilds([this] { dirty_ = true; });
    if (exports_.exists())
        paramObs_ = exports_.observeParameters([this](Lattice::ExportId id, Lattice::ParamChange) {
            if (id == selExport_ || id == changesExport_)
                dirty_ = true;
            else if (shownExports_.contains(id))
                fieldsDirty_ = true;
        });
    shownChanges_ = readChanges(exports_, changesExport_);
    rebuild(resolveSelected());
}

void InspectorPanel::unmount() {
    if (paramObs_ && exports_.exists()) exports_.unobserveParameters(paramObs_);
    if (buildObs_ && tree_) tree_.unobserveBuilds(buildObs_);
    paramObs_ = buildObs_ = 0;
    selExport_ = changesExport_ = Lattice::InvalidExportId;
    dirty_ = fieldsDirty_ = false;
    shownExports_.clear(), fields_.clear(), shownNode_ = Lattice::InvalidNodeId, shownExportCount_ = 0,
                                            LatticePanelBase::unmount();
}

void InspectorPanel::update(float dt) {
    if (!container_ || !tree_) return;
    const bool idleCheck = (pollAccum_ += dt) >= 0.25f;
    if (idleCheck) pollAccum_ = 0.0f;
    if (!dirty_ && !fieldsDirty_ && !idleCheck) return;
    const bool wasDirty = std::exchange(dirty_, false);
    const bool wasFieldsDirty = std::exchange(fieldsDirty_, false);
    if (wasDirty) {
        selExport_ = findSelectedExport(tree_, exports_, root_);
        changesExport_ = findChangesExport(tree_, exports_, root_);
    }
    const auto target = (wasDirty || idleCheck) ? resolveSelected() : shownNode_;
    const size_t expCount = target != Lattice::InvalidNodeId ? exports_.owned(target).size() : 0;
    const int64_t chg = readChanges(exports_, changesExport_);
    if (target != shownNode_ || expCount != shownExportCount_ || chg != shownChanges_)
        return shownChanges_ = chg, rebuild(target);
    if (wasFieldsDirty || idleCheck) {
        for (auto& f : fields_) f.sync();
        if (wasFieldsDirty && host_) host_->requestRedraw();
    }
}

void InspectorPanel::rebuild(Lattice::NodeId target) {
    if (!container_) return;
    events_.clear(), fields_.clear(), shownExports_.clear(), container_->SetInnerRML(""), shownNode_ = target;
    auto* wrap = Rgui::mk(*container_, "div", "lt-panel lt-scroll lt-insp-pad");
    if (!wrap) return;
    if (target == Lattice::InvalidNodeId) {
        shownExportCount_ = 0;
        Rgui::mk(*wrap, "div", "lt-empty", "Select a node in Tree");
        if (host_) host_->requestRedraw();
        return;
    }
    const auto info = tree_.info(target);
    auto* hdr = Rgui::mk(*wrap, "div", "lt-insp-header");
    auto* headRow = Rgui::mk(*hdr, "div", "lt-insp-head-row");
    Rgui::mk(*headRow, "span", "lt-insp-title", info.name.empty() ? tree_.label(target) : info.name);
    if (!info.type.empty()) Rgui::mk(*headRow, "span", "lt-insp-caption", info.type);
    Rgui::mk(*hdr, "div", "lt-insp-path", tree_.path(target));
    const auto owned = exports_.owned(target);
    shownExportCount_ = owned.size();
    for (auto eid : owned) shownExports_.insert(eid);
    const auto ser = findSerializer(tree_, root_);
    const auto ov = overriddenParams(exports_, ser);
    auto onNav = [this](Lattice::NodeId dest) {
        if (const auto sid = findSelectedExport(tree_, exports_, root_); sid != Lattice::InvalidExportId)
            (void)exports_.set(exports_.resolveExport(sid), Lattice::Value{tree_.path(dest)});
        rebuild(dest);
    };
    std::vector<Lattice::ExportId> params, actions;
    for (auto eid : owned) (exports_.kind(eid) == Lattice::ExportKind::Param ? params : actions).push_back(eid);
    bool anyParam = false;
    if (!params.empty()) {
        auto* secTitle = Rgui::mk(*wrap, "div", "lt-section", "PARAMETERS");
        auto* sec = Rgui::mk(*wrap, "div", "lt-section-body");
        for (auto eid : params) {
            anyParam = true;
            std::function<void()> onRev;
            if (ov.contains(eid) && ser != Lattice::InvalidNodeId)
                onRev = [this, ser, eid, target]() {
                    const Lattice::Value arg{int64_t(eid)};
                    (void)invokeAction(exports_, ser, "revert", {&arg, 1});
                    rebuild(target);
                };
            fields_.push_back(Rgui::Ui::ParamField(
                *sec, events_, exports_, eid, host_, [this, target]() { rebuild(target); }, onNav, ov.contains(eid),
                std::move(onRev)));
        }
        if (!anyParam) wrap->RemoveChild(sec), wrap->RemoveChild(secTitle);
    }
    if (!actions.empty()) {
        Rgui::mk(*wrap, "div", "lt-section", "ACTIONS");
        auto* sec = Rgui::mk(*wrap, "div", "lt-actions-wrap");
        for (auto eid : actions) Rgui::Ui::ActionButton(*sec, events_, exports_, target, eid);
    }
    if (!anyParam && actions.empty()) Rgui::mk(*wrap, "div", "lt-empty", "No exports on this node");
    if (host_) host_->requestRedraw();
}

void PackagesPanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    alive_ = std::make_shared<bool>(true);
    mountBase(container, host);
    rebuild();
}

void PackagesPanel::unmount() {
    alive_.reset();
    applyError_.clear();
    lastExportCount_ = 0;
    rows_.clear(), switches_.clear(), LatticePanelBase::unmount();
}

void PackagesPanel::update(float dt) {
    if (!container_ || !tree_ || (pollAccum_ += dt) < 0.5f) return;
    pollAccum_ = 0.0f;
    for (auto ch : tree_.children(root_)) {
        if (tree_.info(ch).name == "Packages") {
            if (exports_.owned(ch).size() != lastExportCount_) return rebuild();
            break;
        }
    }
    for (const auto& r : rows_) {
        const auto val = exports_.value(r.eid);
        if (val && val->is<bool>() && val->get<bool>() != r.liveEnabled) return rebuild();
    }
}

void PackagesPanel::stageToggle(const std::string& id, bool target, bool liveEnabled) {
    applyError_.clear();
    std::unordered_map<std::string, const PkgRow*> byId;
    for (const auto& r : rows_) byId.emplace(r.id, &r);
    std::unordered_set<std::string> visited{id};
    std::queue<std::string> q;
    q.push(id);
    while (!q.empty()) {
        const auto* row = byId.contains(q.front()) ? byId[q.front()] : nullptr;
        q.pop();
        if (!row) continue;
        for (const auto& depId : target ? row->deps : row->requiredBy) {
            if (!visited.insert(depId).second) continue;
            if (const auto sit = staged_.find(depId); sit != staged_.end() && sit->second == !target)
                staged_.erase(sit);
            q.push(depId);
        }
    }
    if (target == liveEnabled)
        staged_.erase(id);
    else
        staged_[id] = target;
}

PackagesPanel::Plan PackagesPanel::computePlan() const {
    Plan plan;
    std::unordered_map<std::string, const PkgRow*> byId;
    for (const auto& r : rows_) {
        plan.effective.emplace(r.id, r.liveEnabled);
        byId.emplace(r.id, &r);
    }
    std::queue<std::string> qOff, qOn;
    for (const auto& [id, want] : staged_) {
        if (auto it = plan.effective.find(id); it != plan.effective.end() && it->second != want) {
            it->second = want;
            (want ? qOn : qOff).push(id);
        }
    }
    for (; !qOff.empty(); qOff.pop()) {
        if (const auto* row = byId[qOff.front()])
            for (const auto& dep : row->requiredBy)
                if (auto it = plan.effective.find(dep); it != plan.effective.end() && it->second) {
                    it->second = false;
                    qOff.push(dep);
                }
    }
    for (; !qOn.empty(); qOn.pop()) {
        if (const auto* row = byId[qOn.front()])
            for (const auto& dep : row->deps)
                if (auto it = plan.effective.find(dep); it != plan.effective.end() && !it->second) {
                    it->second = true;
                    qOn.push(dep);
                }
    }
    std::unordered_set<std::string> visited;
    auto dfs = [&](auto& self, const std::string& id, bool enabling) -> void {
        if (!visited.insert(id).second) return;
        const auto* row = byId.contains(id) ? byId[id] : nullptr;
        if (row) {
            for (const auto& next : enabling ? row->deps : row->requiredBy)
                if (auto it = byId.find(next); it != byId.end() && it->second->liveEnabled != plan.effective[next] &&
                                               plan.effective[next] == enabling)
                    self(self, next, enabling);
            if (row->lifecycle == "restart") plan.needsRestart = true;
        }
        (enabling ? plan.toEnable : plan.toDisable).push_back(id);
    };
    for (const auto& r : rows_) {
        if (r.liveEnabled && !plan.effective[r.id]) dfs(dfs, r.id, false);
        if (!r.liveEnabled && plan.effective[r.id]) dfs(dfs, r.id, true);
    }
    return plan;
}

void PackagesPanel::applyStaged() {
    const auto plan = computePlan();
    std::unordered_map<std::string, Lattice::ExportId> ids;
    for (const auto& r : rows_) ids.emplace(r.id, r.eid);
    auto exports = exports_;
    std::weak_ptr<bool> alive = alive_;
    std::string error;
    for (const auto& id : plan.toDisable) {
        if (auto it = ids.find(id); it != ids.end()) {
            if (auto res = exports.set(exports.resolveExport(it->second), Lattice::Value{false}); !res) {
                error = id + ": " + res.rejection().message;
                break;
            }
        }
    }
    if (error.empty()) {
        for (const auto& id : plan.toEnable) {
            if (auto it = ids.find(id); it != ids.end()) {
                if (auto res = exports.set(exports.resolveExport(it->second), Lattice::Value{true}); !res) {
                    error = id + ": " + res.rejection().message;
                    break;
                }
            }
        }
    }
    if (alive.expired()) return;
    applyError_ = std::move(error);
    if (applyError_.empty()) staged_.clear();
    rebuild();
}

void PackagesPanel::rebuild() {
    if (!container_ || !tree_) return;
    events_.clear(), rows_.clear(), switches_.clear(), container_->SetInnerRML("");
    auto* panel = Rgui::mk(*container_, "div", "lt-panel");
    if (!panel) return;
    Lattice::NodeId pkgsNode = Lattice::InvalidNodeId;
    for (auto ch : tree_.children(root_))
        if (tree_.info(ch).name == "Packages") {
            pkgsNode = ch;
            break;
        }
    if (pkgsNode == Lattice::InvalidNodeId) return void(Rgui::mk(*panel, "div", "lt-empty", "No Packages branch"));
    lastExportCount_ = exports_.owned(pkgsNode).size();
    std::unordered_map<std::string, PkgRow> meta;
    if (const auto arrVal = invokeAction(exports_, pkgsNode, "list"); arrVal && arrVal->is<Lattice::Array>()) {
        for (const auto& item : arrVal->get<Lattice::Array>()) {
            const auto* obj = item.is<Lattice::ObjectPtr>() ? item.get<Lattice::ObjectPtr>().get() : nullptr;
            if (!obj || !obj->contains("id")) continue;
            PkgRow row;
            row.id = obj->at("id").toString();
            row.status = obj->contains("status") ? obj->at("status").toString() : std::string{};
            if (obj->contains("version")) row.version = obj->at("version").toString();
            if (obj->contains("lifecycle")) row.lifecycle = obj->at("lifecycle").toString();
            if (obj->contains("dependencies") && obj->at("dependencies").is<Lattice::Array>())
                for (const auto& d : obj->at("dependencies").get<Lattice::Array>())
                    if (const auto* dobj = d.is<Lattice::ObjectPtr>() ? d.get<Lattice::ObjectPtr>().get() : nullptr;
                        dobj && dobj->contains("id"))
                        row.deps.push_back(dobj->at("id").toString());
            if (obj->contains("requiredBy") && obj->at("requiredBy").is<Lattice::Array>())
                for (const auto& r : obj->at("requiredBy").get<Lattice::Array>())
                    if (r.is<std::string>()) row.requiredBy.push_back(r.get<std::string>());
            meta.emplace(row.id, std::move(row));
        }
    }
    for (auto eid : exports_.owned(pkgsNode)) {
        const auto name = exports_.name(eid);
        const auto val = exports_.value(eid);
        if (exports_.kind(eid) != Lattice::ExportKind::Param || name == "paths" || !val || !val->is<bool>()) continue;
        PkgRow row;
        if (auto it = meta.find(std::string(name)); it != meta.end()) row = std::move(it->second);
        row.id = std::string(name);
        row.liveEnabled = val->get<bool>();
        row.eid = eid;
        if (row.status.empty()) row.status = row.liveEnabled ? "loaded" : "disabled";
        rows_.push_back(std::move(row));
    }
    for (auto it = staged_.begin(); it != staged_.end();) {
        const auto fit = std::ranges::find(rows_, it->first, &PkgRow::id);
        it = (fit == rows_.end() || fit->liveEnabled == it->second) ? staged_.erase(it) : std::next(it);
    }
    const auto plan = computePlan();
    if (!applyError_.empty()) Rgui::mk(*panel, "div", "lt-empty", applyError_);
    if (!plan.toDisable.empty() || !plan.toEnable.empty()) {
        auto* bar = Rgui::mk(*panel, "div", "lt-pkg-bar");
        Rgui::mk(*bar, "span", "lt-pkg-bar-info",
                 std::format("+{} / -{}{}", plan.toEnable.size(), plan.toDisable.size(),
                             plan.needsRestart ? " (restart)" : ""));
        auto* acts = Rgui::mk(*bar, "div", "lt-pkg-bar-acts");
        Rgui::Ui::Button(*acts, events_, "Apply", [this] { applyStaged(); });
        Rgui::Ui::GhostButton(*acts, events_, "Cancel", [this] {
            applyError_.clear();
            staged_.clear();
            rebuild();
        });
    }
    auto* wrap = Rgui::mk(*panel, "div", "lt-scroll");
    if (!wrap) return;
    for (const auto& r : rows_) {
        const bool want = plan.effective.at(r.id);
        const bool changed = want != r.liveEnabled;
        auto* row = Rgui::mk(*wrap, "div", changed ? "lt-pkg-row staged" : "lt-pkg-row");
        auto* left = Rgui::mk(*row, "div", "lt-pkg-info");
        Rgui::mk(*left, "img", "lt-pkg-icon")->SetAttribute("src", "icon://package");
        Rgui::mk(*left, "span", "lt-pkg-name", r.id);
        std::string st = r.status == "loaded" && !r.version.empty() ? ("v" + r.version) : r.status;
        if (changed)
            st = want ? (r.lifecycle == "restart" ? "+restart" : "+staged")
                      : (r.lifecycle == "restart" ? "-restart" : "-staged");
        if (!st.empty()) Rgui::mk(*left, "span", "lt-pkg-status", st);
        auto sw = Rgui::Ui::Switch(*row, events_, [this, id = r.id, live = r.liveEnabled](bool on) {
            stageToggle(id, on, live);
            rebuild();
        });
        if (auto* el = sw.element()) el->SetClass("checked", want);
        switches_.push_back(std::move(sw));
    }
}

} // namespace LatticeRgui
