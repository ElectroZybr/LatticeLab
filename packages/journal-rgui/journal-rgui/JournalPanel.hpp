#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <rgui/EventScope.hpp>
#include <rgui/ViewAPI.hpp>

namespace JournalRgui {

/// Live message journal panel reading /Journal via ExportsView (zero direct coupling to Journal.core).
class JournalPanel final : public Rgui::ViewAPI {
public:
    JournalPanel(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root);
    ~JournalPanel() override { unmount(); }

    std::string_view title() const override { return "Journal"; }
    std::string_view icon() const override { return "journal"; }
    std::filesystem::path stylesheet() const override;

    void mount(Rml::Element& container, Rgui::PanelHost& host) override;
    void unmount() override;
    void update(float dt) override;

private:
    Lattice::NodeId findJournal() const;
    void rebuildRows();

    Lattice::TreeView tree_;
    Lattice::ExportsView exports_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Rml::Element* container_ = nullptr;
    Rml::Element* listEl_ = nullptr;
    Rgui::PanelHost* host_ = nullptr;
    Rgui::EventScope barEvents_;
    std::string levelFilter_ = "all";
    int64_t lastTotal_ = -1;
    int64_t lastUnread_ = -1;
    float pollAccum_ = 0.0f;
};

} // namespace JournalRgui
