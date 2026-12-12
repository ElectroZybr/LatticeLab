#include "Panels.hpp"

#include <algorithm>

#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Event.h>
#include <rgui/Dom.hpp>

namespace LatticeRgui {
namespace {

Lattice::ExportId findSelectedExport(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root) {
    if (!tree || !exports) return Lattice::InvalidExportId;
    for (auto ch : tree.children(root))
        if (tree.info(ch).type == "Rgui") return exports.find(ch, "selected");
    return Lattice::InvalidExportId;
}

} // namespace

std::filesystem::path latticeStylesheet() {
    return Rgui::resolvePackageConfig("lattice-rgui", "lattice-rgui", LATTICE_RGUI_CONFIG, "lattice.css");
}

// --- TreePanel ---

TreePanel::TreePanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root)
    : tree_(tree), exports_(exports), root_(root) {}

std::string TreePanel::currentSelected() const {
    const auto id = findSelectedExport(tree_, exports_, root_);
    if (id != Lattice::InvalidExportId)
        if (auto v = exports_.value(id); v && v->is<std::string>()) return v->get<std::string>();
    return {};
}

void TreePanel::selectPath(const std::string& path) {
    if (const auto id = findSelectedExport(tree_, exports_, root_); id != Lattice::InvalidExportId)
        (void)exports_.set(exports_.resolveExport(id), Lattice::Value{path});
    lastSelected_ = path;
    rebuild();
    if (host_) host_->requestRedraw();
}

void TreePanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    container_ = &container;
    host_ = &host;
    host_->attachStylesheet(Rgui::Ui::controlsStylesheet());

    auto* wrap = Rgui::mk(*container_, "div", "lt-panel");
    if (!wrap) return;
    auto* search = Rgui::mk(*wrap, "div", "lt-search-box");
    Rgui::mk(*search, "img", "lt-search-icon")->SetAttribute("src", "icon://search");
    auto* inp = Rgui::mk(*search, "input", "rgui-input lt-search");
    inp->SetAttribute("type", "text");
    inp->SetAttribute("placeholder", "Search...");
    shellEvents_.on(inp, Rml::EventId::Focus, [bo = search->GetObserverPtr()](Rml::Event&) {
        if (bo) bo->SetClass("focused", true);
    });
    shellEvents_.on(inp, Rml::EventId::Blur, [bo = search->GetObserverPtr()](Rml::Event&) {
        if (bo) bo->SetClass("focused", false);
    });
    shellEvents_.on(inp, Rml::EventId::Change, [this, obs = inp->GetObserverPtr()](Rml::Event&) {
        if (auto* f = dynamic_cast<Rml::ElementFormControlInput*>(obs.get())) {
            filter_ = Rgui::lowerAscii(f->GetValue());
            rebuild();
        }
    });
    listEl_ = Rgui::mk(*wrap, "div", "lt-scroll");
    lastSelected_ = currentSelected();
    rebuild();
}

void TreePanel::unmount() {
    rowEvents_.clear();
    shellEvents_.clear();
    listEl_ = nullptr;
    host_ = nullptr;
    if (auto* c = std::exchange(container_, nullptr)) c->SetInnerRML("");
}

void TreePanel::update(float dt) {
    if (!container_ || !tree_ || (pollAccum_ += dt) < 0.2f) return;
    pollAccum_ = 0.0f;
    const auto sel = currentSelected();
    size_t count = 0;
    for (const auto& _ : tree_.subtree(root_)) ++count;
    if (sel != lastSelected_ || count != lastNodeCount_) {
        lastSelected_ = sel;
        rebuild();
    }
}

void TreePanel::rebuild() {
    if (!listEl_ || !tree_) return;
    rowEvents_.clear();
    listEl_->SetInnerRML("");

    lastNodeCount_ = 0;
    size_t skipDepth = size_t(-1);
    for (const auto& [node, depth] : tree_.subtree(root_)) {
        ++lastNodeCount_;
        if (depth > skipDepth) continue;
        skipDepth = size_t(-1);
        const auto info = tree_.info(node);
        if (info.state != Lattice::NodeState::Active) continue;
        const auto path = tree_.path(node), label = tree_.label(node);
        const bool hasChildren = !tree_.children(node).empty(), isCollapsed = collapsed_.contains(node);
        if (isCollapsed && filter_.empty()) skipDepth = depth;
        if (!filter_.empty() && !Rgui::lowerAscii(label).contains(filter_) && !Rgui::lowerAscii(path).contains(filter_))
            continue;

        auto* row = Rgui::mk(*listEl_, "div", path == lastSelected_ ? "lt-tree-row selected" : "lt-tree-row");
        for (size_t g = 0; g < depth; ++g) Rgui::mk(*row, "span", "lt-tree-guide");

        auto* twisty = Rgui::mk(*row, "span", "lt-tree-twisty");
        if (hasChildren) {
            Rgui::mk(*twisty, "img", "lt-tree-chev")
                ->SetAttribute("src", isCollapsed ? "icon://chevron-right" : "icon://chevron-down");
            rowEvents_.on(twisty, Rml::EventId::Click, [this, node](Rml::Event& ev) {
                ev.StopPropagation();
                collapsed_.contains(node) ? void(collapsed_.erase(node)) : void(collapsed_.insert(node));
                rebuild();
            });
        }
        auto* lbl = Rgui::mk(*row, "span", "lt-tree-label");
        if (!info.type.empty() && !info.name.empty() && info.type != info.name) {
            Rgui::mk(*lbl, "span", "lt-type", info.type);
            Rgui::mk(*lbl, "span", "lt-sep", ":");
            Rgui::mk(*lbl, "span", "lt-name", info.name);
        } else {
            Rgui::mk(*lbl, "span", "lt-type", !info.name.empty() ? info.name : label);
        }
        rowEvents_.on(row, Rml::EventId::Click, [this, path](Rml::Event&) { selectPath(path); });
    }
}

// --- InspectorPanel ---

InspectorPanel::InspectorPanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root)
    : tree_(tree), exports_(exports), root_(root) {}

Lattice::NodeId InspectorPanel::resolveSelected() const {
    const auto id = findSelectedExport(tree_, exports_, root_);
    std::string target;
    if (id != Lattice::InvalidExportId)
        if (auto v = exports_.value(id); v && v->is<std::string>()) target = v->get<std::string>();
    if (target.empty()) return Lattice::InvalidNodeId;
    for (const auto& [node, depth] : tree_.subtree(root_))
        if (tree_.path(node) == target) return node;
    return Lattice::InvalidNodeId;
}

void InspectorPanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    container_ = &container;
    host_ = &host;
    host_->attachStylesheet(Rgui::Ui::controlsStylesheet());
    rebuild(resolveSelected());
}

void InspectorPanel::unmount() {
    events_.clear();
    fields_.clear();
    shownNode_ = Lattice::InvalidNodeId;
    shownExportCount_ = 0;
    host_ = nullptr;
    if (auto* c = std::exchange(container_, nullptr)) c->SetInnerRML("");
}

void InspectorPanel::update(float dt) {
    if (!container_ || !tree_ || (pollAccum_ += dt) < 0.15f) return;
    pollAccum_ = 0.0f;
    const auto target = resolveSelected();
    const size_t expCount = target != Lattice::InvalidNodeId ? exports_.owned(target).size() : 0;
    if (target != shownNode_ || expCount != shownExportCount_) return rebuild(target);
    for (auto& f : fields_) f.sync();
}

void InspectorPanel::rebuild(Lattice::NodeId target) {
    if (!container_) return;
    events_.clear();
    fields_.clear();
    container_->SetInnerRML("");
    shownNode_ = target;

    auto* wrap = Rgui::mk(*container_, "div", "lt-panel lt-scroll lt-insp-pad");
    if (!wrap) return;
    if (target == Lattice::InvalidNodeId) {
        shownExportCount_ = 0;
        Rgui::mk(*wrap, "div", "lt-empty", "Select a node in Tree");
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
    std::vector<Lattice::ExportId> params, actions;
    for (auto eid : owned) (exports_.kind(eid) == Lattice::ExportKind::Param ? params : actions).push_back(eid);

    if (!params.empty()) {
        Rgui::mk(*wrap, "div", "lt-section", "PARAMETERS");
        auto* sec = Rgui::mk(*wrap, "div", "lt-section-body");
        for (auto eid : params)
            fields_.push_back(
                Rgui::Ui::ParamField(*sec, events_, exports_, eid, host_, [this, target]() { rebuild(target); }));
    }
    if (!actions.empty()) {
        Rgui::mk(*wrap, "div", "lt-section", "ACTIONS");
        auto* sec = Rgui::mk(*wrap, "div", "lt-actions-wrap");
        for (auto eid : actions) Rgui::Ui::ActionButton(*sec, events_, exports_, target, eid);
    }
    if (params.empty() && actions.empty()) Rgui::mk(*wrap, "div", "lt-empty", "No exports on this node");
}

// --- PackagesPanel ---

PackagesPanel::PackagesPanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root)
    : tree_(tree), exports_(exports), root_(root) {}

void PackagesPanel::mount(Rml::Element& container, Rgui::PanelHost& host) {
    unmount();
    container_ = &container;
    host_ = &host;
    host_->attachStylesheet(Rgui::Ui::controlsStylesheet());
    rebuild();
}

void PackagesPanel::unmount() {
    events_.clear();
    switches_.clear();
    host_ = nullptr;
    if (auto* c = std::exchange(container_, nullptr)) c->SetInnerRML("");
}

void PackagesPanel::update(float dt) {
    if (!container_ || !tree_ || (pollAccum_ += dt) < 0.5f) return;
    pollAccum_ = 0.0f;
    for (auto& sw : switches_) sw.sync();
}

void PackagesPanel::rebuild() {
    if (!container_ || !tree_) return;
    events_.clear();
    switches_.clear();
    container_->SetInnerRML("");

    auto* wrap = Rgui::mk(*container_, "div", "lt-panel lt-scroll");
    if (!wrap) return;
    Lattice::NodeId pkgsNode = Lattice::InvalidNodeId;
    for (auto ch : tree_.children(root_))
        if (tree_.info(ch).name == "Packages") {
            pkgsNode = ch;
            break;
        }
    if (pkgsNode == Lattice::InvalidNodeId) {
        Rgui::mk(*wrap, "div", "lt-empty", "No Packages branch");
        return;
    }
    const auto children = tree_.children(pkgsNode);
    lastCount_ = children.size();
    for (auto pkg : children) {
        auto* row = Rgui::mk(*wrap, "div", "lt-pkg-row");
        auto* left = Rgui::mk(*row, "div", "lt-pkg-info");
        Rgui::mk(*left, "img", "lt-pkg-icon")->SetAttribute("src", "icon://package");
        Rgui::mk(*left, "span", "lt-pkg-name", tree_.info(pkg).name);
        if (auto stId = exports_.find(pkg, "status"); stId != Lattice::InvalidExportId)
            if (auto st = exports_.value(stId)) Rgui::mk(*left, "span", "lt-pkg-status", st->toString());
        if (auto enId = exports_.find(pkg, "enabled"); enId != Lattice::InvalidExportId)
            switches_.push_back(Rgui::Ui::Switch(*row, events_, {}, exports_, enId));
    }
}

} // namespace LatticeRgui
