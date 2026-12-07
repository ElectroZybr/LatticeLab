#pragma once

#include <lattice-tools/Value.hpp>
#include <nlohmann/json.hpp>
#include <optional>

namespace StdIo {

nlohmann::json toJson(const Lattice::Value& value);

// Empty for null and for anything holding null in an array: Value has no null; a null object key is dropped.
std::optional<Lattice::Value> valueFromJson(const nlohmann::json& input);

}
