#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <nlohmann/json.hpp>
#include <functional>

namespace Wgui {

using TitleBarLinkDescription = std::function<nlohmann::json(Lattice::ExportId)>;
nlohmann::json titleBarCategories(Lattice::NodeSystem& nodes, Lattice::NodeId bar,
                                  const TitleBarLinkDescription& describeLink, const nlohmann::json& panelViews);

}
