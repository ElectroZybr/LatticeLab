#pragma once

#include <functional>
#include <string>

#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/ui/EventScope.hpp>
#include <rgui/ui/controls/Controls.hpp>

namespace Rgui::Ui {

struct FieldRow {
    Rml::ObserverPtr<El> row;
    Control control;
    std::function<void()> syncFn;
    void sync() {
        control.sync();
        if (syncFn) syncFn();
    }
};

/// Builds one live parameter row directly over ExportsView (handles links, bool, choices, numbers, strings).
FieldRow ParamField(El& parent, EventScope& scope, Lattice::ExportsView exports, Lattice::ExportId id,
                    Rgui::PanelHost* host = nullptr, std::function<void()> onStructureChange = {},
                    std::function<void(Lattice::NodeId)> onNavigate = {}, bool modified = false,
                    std::function<void()> onRevert = {});

/// Builds one compact action button directly invoking ExportsView::invoke.
El* ActionButton(El& parent, EventScope& scope, Lattice::ExportsView exports, Lattice::NodeId owner,
                 Lattice::ExportId id);

} // namespace Rgui::Ui
