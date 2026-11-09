#pragma once

#include <lattice-tools/Value.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace Wgui {

// Converts to the type of `shape`, as a param or an argument expects it; empty when it does not fit.
std::optional<Lattice::Value> fromJson(const nlohmann::json& input, const Lattice::Value& shape);

std::string_view typeName(const Lattice::Value& value);

}
