#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <nlohmann/json.hpp>
#include <functional>

namespace Wgui {

using TitleBarLinkDescription = std::function<nlohmann::json(Lattice::ExportId)>;
Lattice::NodeId resolveTitleBarNode(const Lattice::TreeView& tree, Lattice::NodeId from, std::string_view path);
nlohmann::json titleBarContents(Lattice::NodeSystem& nodes, Lattice::NodeId bar,
                                const TitleBarLinkDescription& describeLink, const nlohmann::json& panelViews);

}
