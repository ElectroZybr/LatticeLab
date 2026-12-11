#include "Json.hpp"
#include "Inspector.hpp"

#include <json/ValueJson.hpp>

namespace Wgui {

std::optional<Lattice::Value> fromJson(const nlohmann::json& input, const Lattice::Value& shape) {
    const auto parsed = Json::valueFromJson(input);
    return parsed ? coerceValue(*parsed, shape) : std::nullopt;
}

} // namespace Wgui
