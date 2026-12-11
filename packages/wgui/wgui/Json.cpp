#include "Json.hpp"

#include <glm/glm.hpp>
#include <json/ValueJson.hpp>
#include <type_traits>
#include <variant>

namespace Wgui {
namespace {
using Lattice::Value;
using nlohmann::json;

template<int N>
std::optional<Value> vectorFromJson(const json& input) {
    if (!input.is_array() || input.size() != N) return std::nullopt;
    glm::vec<N, float> vector{};
    for (int i = 0; i < N; ++i) {
        if (!input[i].is_number()) return std::nullopt;
        vector[i] = input[i].get<float>();
    }
    return Value(vector);
}
}

std::optional<Value> fromJson(const json& input, const Value& shape) {
    return std::visit(
        [&input](const auto& item) -> std::optional<Value> {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, Lattice::StringPtr>) {
                // An empty string pointer takes any value: an action argument of type Value, a cell without a form.
                if (!item) return Json::valueFromJson(input);
                return input.is_string() ? std::optional<Value>(input.get<std::string>()) : std::nullopt;
            } else if constexpr (std::is_same_v<T, int64_t>)
                return input.is_number_integer() ? std::optional<Value>(input.get<int64_t>()) : std::nullopt;
            else if constexpr (std::is_same_v<T, double>)
                return input.is_number() ? std::optional<Value>(input.get<double>()) : std::nullopt;
            else if constexpr (std::is_same_v<T, bool>)
                return input.is_boolean() ? std::optional<Value>(input.get<bool>()) : std::nullopt;
            else if constexpr (std::is_same_v<T, glm::vec2>)
                return vectorFromJson<2>(input);
            else if constexpr (std::is_same_v<T, glm::vec3>)
                return vectorFromJson<3>(input);
            else if constexpr (std::is_same_v<T, glm::vec4>)
                return vectorFromJson<4>(input);
            else if constexpr (std::is_same_v<T, Lattice::ArrayPtr>)
                return input.is_array() ? Json::valueFromJson(input) : std::nullopt;
            else
                return input.is_object() ? Json::valueFromJson(input) : std::nullopt;
        },
        static_cast<const Value::variant&>(shape));
}

std::string_view typeName(const Value& value) {
    static constexpr std::string_view names[] = {"string", "int",  "float", "bool",  "vec2",
                                                 "vec3",   "vec4", "array", "object"};
    return names[value.index()];
}

}
