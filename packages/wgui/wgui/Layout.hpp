#pragma once

#include <nlohmann/json_fwd.hpp>

namespace Wgui {

/// Convert the layout document into window geometry, resolving its named areas.
nlohmann::json parseLayout(const nlohmann::json& document);
nlohmann::json captureLayout(const nlohmann::json& preset, const nlohmann::json& windows, const nlohmann::json& groups);

}
