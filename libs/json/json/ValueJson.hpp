#pragma once

#include <glm/glm.hpp>
#include <lattice-tools/Value.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <type_traits>
#include <variant>

namespace Json {

namespace detail {
template<int N>
inline nlohmann::json vectorToJson(const glm::vec<N, float>& vector) {
    nlohmann::json result = nlohmann::json::array();
    for (int i = 0; i < N; ++i) result.push_back(vector[i]);
    return result;
}
} // namespace detail

inline nlohmann::json toJson(const Lattice::Value& value) {
    return std::visit(
        [](const auto& item) -> nlohmann::json {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, Lattice::StringPtr>)
                return item ? nlohmann::json(*item) : nlohmann::json();
            else if constexpr (std::is_same_v<T, Lattice::ArrayPtr>) {
                nlohmann::json result = nlohmann::json::array();
                if (item)
                    for (const auto& element : *item) result.push_back(toJson(element));
                return result;
            } else if constexpr (std::is_same_v<T, Lattice::ObjectPtr>) {
                nlohmann::json result = nlohmann::json::object();
                if (item)
                    for (const auto& [key, element] : *item) result[key] = toJson(element);
                return result;
            } else if constexpr (std::is_same_v<T, glm::vec2> || std::is_same_v<T, glm::vec3> ||
                                 std::is_same_v<T, glm::vec4>)
                return detail::vectorToJson(item);
            else
                return nlohmann::json(item);
        },
        static_cast<const Lattice::Value::variant&>(value));
}

// Empty for null and for anything holding null in an array: Value has no null; a null object key is dropped.
inline std::optional<Lattice::Value> valueFromJson(const nlohmann::json& input) {
    if (input.is_string()) return Lattice::Value(input.get<std::string>());
    if (input.is_boolean()) return Lattice::Value(input.get<bool>());
    if (input.is_number_integer()) return Lattice::Value(input.get<int64_t>());
    if (input.is_number()) return Lattice::Value(input.get<double>());
    if (input.is_array()) {
        Lattice::Array array;
        array.reserve(input.size());
        for (const auto& item : input) {
            auto converted = valueFromJson(item);
            if (!converted) return std::nullopt;
            array.push_back(std::move(*converted));
        }
        return Lattice::Value(std::move(array));
    }
    if (input.is_object()) {
        Lattice::Object object;
        for (const auto& [key, item] : input.items()) {
            if (item.is_null()) continue;
            auto converted = valueFromJson(item);
            if (!converted) return std::nullopt;
            object.emplace(key, std::move(*converted));
        }
        return Lattice::Value(std::move(object));
    }
    return std::nullopt;
}

} // namespace Json
