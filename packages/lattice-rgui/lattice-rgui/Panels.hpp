#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/ui/views/Views.hpp>

namespace LatticeRgui {

std::filesystem::path latticeStylesheet();

/// Shared base state for Lattice panels reading TreeView/ExportsView directly.
struct LatticePanelBase : public Rgui::ViewAPI {
    LatticePanelBase(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root)
        : tree_(tree), exports_(exports), root_(root) {}
    std::filesystem::path stylesheet() const override { return latticeStylesheet(); }
    void unmount() override {
        events_.clear();
        host_ = nullptr;
        if (auto* c = std::exchange(container_, nullptr)) c->SetInnerRML("");
    }

protected:
    void mountBase(Rml::Element& container, Rgui::PanelHost& host) {
        container_ = &container;
        host_ = &host;
        host.attachStylesheet(Rgui::Ui::controlsStylesheet());
    }
    Lattice::TreeView tree_;
    Lattice::ExportsView exports_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Rml::Element* container_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rgui::EventScope events_;
    float pollAccum_ = 0.0f;
};

/// Live Lattice node hierarchy panel reading TreeView directly (zero mirrors).
class TreePanel final : public LatticePanelBase {
public:
    using LatticePanelBase::LatticePanelBase;
    ~TreePanel() override { unmount(); }
    std::string_view title() const override { return "Tree"; }
    std::string_view icon() const override { return "tree"; }
    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    void rebuild();
    void applySelectedClass(const std::string& path);
    void selectPath(const std::string& path);
    Rml::Element* listEl_ = nullptr;
    Rgui::EventScope rowEvents_;
    std::unordered_map<Lattice::NodeId, bool> expanded_;
    std::unordered_map<std::string, Rml::Element*> rowEls_;
    std::string filter_, lastSelected_;
    size_t lastNodeCount_ = 0;
    Lattice::ExportId selExport_ = Lattice::InvalidExportId;
    uint64_t buildObs_ = 0, paramObs_ = 0;
    bool treeDirty_ = false, selDirty_ = false;
};

/// Live parameter & action inspector for the currently selected node (/Rgui/selected).
class InspectorPanel final : public LatticePanelBase {
public:
    using LatticePanelBase::LatticePanelBase;
    ~InspectorPanel() override { unmount(); }
    std::string_view title() const override { return "Inspector"; }
    std::string_view icon() const override { return "sliders"; }
    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    void rebuild(Lattice::NodeId target);
    Lattice::NodeId resolveSelected() const;
    std::vector<Rgui::Ui::FieldRow> fields_;
    std::unordered_set<Lattice::ExportId> shownExports_;
    Lattice::NodeId shownNode_ = Lattice::InvalidNodeId;
    Lattice::ExportId selExport_ = Lattice::InvalidExportId, changesExport_ = Lattice::InvalidExportId;
    size_t shownExportCount_ = 0;
    int64_t shownChanges_ = -1;
    uint64_t buildObs_ = 0, paramObs_ = 0;
    bool dirty_ = false, fieldsDirty_ = false;
};

/// Package list panel over /Packages FileSet with Factorio-style staged Apply/Cancel.
class PackagesPanel final : public LatticePanelBase {
public:
    using LatticePanelBase::LatticePanelBase;
    ~PackagesPanel() override { unmount(); }
    std::string_view title() const override { return "Packages"; }
    std::string_view icon() const override { return "package"; }
    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    struct PkgRow {
        std::string id, status, version, lifecycle;
        bool liveEnabled = false;
        std::vector<std::string> deps, requiredBy;
        Lattice::ExportId eid = Lattice::InvalidExportId;
    };
    struct Plan {
        std::unordered_map<std::string, bool> effective;
        std::vector<std::string> toDisable, toEnable;
        bool needsRestart = false;
    };
    Plan computePlan() const;
    void stageToggle(const std::string& id, bool target, bool liveEnabled);
    void rebuild();
    void applyStaged();
    std::vector<PkgRow> rows_;
    std::unordered_map<std::string, bool> staged_;
    std::vector<Rgui::Ui::Control> switches_;
    std::string applyError_;
    size_t lastExportCount_ = 0;
    std::shared_ptr<bool> alive_;
};

} // namespace LatticeRgui
