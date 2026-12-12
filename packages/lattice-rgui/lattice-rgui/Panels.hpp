#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/ui/ExportWatch.hpp>
#include <rgui/ui/views/Views.hpp>

namespace LatticeRgui {

std::filesystem::path latticeStylesheet();

/// Live Lattice node hierarchy panel reading TreeView directly (zero mirrors).
class TreePanel final : public Rgui::ViewAPI {
public:
    TreePanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root);
    ~TreePanel() override { unmount(); }

    std::string_view title() const override { return "Tree"; }
    std::string_view icon() const override { return "tree"; }
    std::filesystem::path stylesheet() const override { return latticeStylesheet(); }

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    void rebuild();
    std::string currentSelected() const;
    void selectPath(const std::string& path);

    Lattice::TreeView tree_;
    ExportsView exports_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Rml::Element* container_ = nullptr;
    Rml::Element* listEl_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rgui::EventScope shellEvents_, rowEvents_;
    std::unordered_set<Lattice::NodeId> collapsed_;
    std::string filter_, lastSelected_;
    size_t lastNodeCount_ = 0;
    float pollAccum_ = 0.0f;
};

/// Live parameter & action inspector for the currently selected node (/Rgui/selected).
class InspectorPanel final : public Rgui::ViewAPI {
public:
    InspectorPanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root);
    ~InspectorPanel() override { unmount(); }

    std::string_view title() const override { return "Inspector"; }
    std::string_view icon() const override { return "sliders"; }
    std::filesystem::path stylesheet() const override { return latticeStylesheet(); }

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    void rebuild(Lattice::NodeId target);
    Lattice::NodeId resolveSelected() const;

    Lattice::TreeView tree_;
    ExportsView exports_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Rml::Element* container_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rgui::EventScope events_;
    std::vector<Rgui::Ui::FieldRow> fields_;
    Lattice::NodeId shownNode_ = Lattice::InvalidNodeId;
    size_t shownExportCount_ = 0;
    std::string lastPath_;
    float pollAccum_ = 0.0f;
};

/// Live package list panel over /Packages children.
class PackagesPanel final : public Rgui::ViewAPI {
public:
    PackagesPanel(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root);
    ~PackagesPanel() override { unmount(); }

    std::string_view title() const override { return "Packages"; }
    std::string_view icon() const override { return "package"; }
    std::filesystem::path stylesheet() const override { return latticeStylesheet(); }

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    void rebuild();

    Lattice::TreeView tree_;
    ExportsView exports_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Rml::Element* container_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rgui::EventScope events_;
    std::vector<Rgui::Ui::Control> switches_;
    size_t lastCount_ = 0;
    float pollAccum_ = 0.0f;
};

} // namespace LatticeRgui
