#include "Layout.hpp"
#include "GroupBounds.hpp"

#include <array>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Wgui {
using nlohmann::json;
namespace {
constexpr std::array<std::string_view, 5> Tabs{"standard", "icons", "segments", "title", "none"};
constexpr std::array<std::string_view, 5> Edges{"", "top", "bottom", "left", "right"};
constexpr double LayoutTolerance = 1e-6;

void validateStyle(const std::string& name, const json& style) {
    if (name.empty() || !std::ranges::contains(Tabs, style.value("tabs", std::string("standard"))) ||
        !std::ranges::contains(Edges, style.value("edge", std::string{})))
        throw std::invalid_argument(std::format("Invalid layout group '{}'", name));
}

void validateFold(const std::string& name, const json& folded) {
    folded.get_ref<const json::object_t&>();
    if (folded.empty()) return;
    const auto size = folded.at("size").get<double>();
    const auto axis = folded.value("axis", std::string{});
    const auto letter = folded.value("letter", std::string{});
    if (!std::isfinite(size) || size <= 0 || (axis != "x" && axis != "y" && letter != "h" && letter != "v"))
        throw std::invalid_argument(std::format("Invalid folded layout group '{}'", name));
    if (folded.contains("before")) validateStyle(name, folded.at("before"));
}
}

json parseLayout(const json& document) {
    const auto& layout = document.at("Wgui").at("layout");
    const auto& windows = layout.at("LayoutWindow").get_ref<const json::object_t&>();
    const auto groups = layout.value("LayoutGroup", json::object());
    const auto& groupObjects = groups.get_ref<const json::object_t&>();
    if (!windows.contains("main")) throw std::invalid_argument("The layout needs a main window");

    for (const auto& [name, group] : groupObjects) {
        validateStyle(name, group);
        if (group.contains("collapsed")) validateFold(name, group.at("collapsed"));
    }

    std::unordered_set<std::string> placedGroups;
    auto result = json::array();
    for (const auto& [name, window] : windows) {
        const auto monitor = window.value("monitor", std::string("primary"));
        if (name.empty() || (monitor != "primary" && monitor != "secondary"))
            throw std::invalid_argument(std::format("Invalid layout window '{}'", name));
        if (const auto fixed = window.find("rects"); fixed != window.end()) {
            if (window.contains("root") || window.contains("splits") || window.contains("backgrounds"))
                throw std::invalid_argument(std::format("Window '{}' mixes splits and rectangles", name));
            auto rects = json::array();
            std::vector<std::array<double, 4>> occupied;
            std::unordered_map<std::string, double> resolved;
            std::unordered_set<std::string> resolving;
            const auto coordinate = [&](const auto& self, const std::string& key, std::string_view side) -> double {
                const auto address = std::format("{}.{}", key, side);
                if (const auto found = resolved.find(address); found != resolved.end()) return found->second;
                if (!resolving.insert(address).second)
                    throw std::invalid_argument(std::format("Cyclic layout edge link '{}'", address));
                const auto& value = fixed->at(key).at(side);
                double result;
                if (value.is_string() && value.get_ref<const std::string&>().starts_with('&')) {
                    const auto [group, edge] =
                        splitSide(std::string_view(value.get_ref<const std::string&>()).substr(1));
                    if (!fixed->contains(group) || sideAxis(edge) != sideAxis(side))
                        throw std::invalid_argument(std::format("Invalid layout edge link '{}'", address));
                    result = self(self, std::string(group), edge);
                } else if (value.is_number()) {
                    result = value.get<double>();
                    if (!std::isfinite(result) || result < 0 || result > 1)
                        throw std::invalid_argument(std::format("Invalid layout edge '{}'", address));
                } else {
                    throw std::invalid_argument(std::format("Invalid layout edge '{}'", address));
                }
                resolved.emplace(address, result);
                resolving.erase(address);
                return result;
            };
            for (const auto& [key, value] : fixed->get_ref<const json::object_t&>()) {
                if (!groupObjects.contains(key) || !placedGroups.insert(key).second)
                    throw std::invalid_argument(std::format("Unknown or repeated layout group '{}'", key));
                if (!value.is_object() || value.size() != GroupSides.size())
                    throw std::invalid_argument(std::format("Invalid rectangle of layout group '{}'", key));
                auto record = json{{"group", key}, {"links", json::object()}};
                std::array<double, 4> box;
                for (size_t index = 0; index < GroupSides.size(); ++index) {
                    const auto side = GroupSides[index];
                    box[index] = coordinate(coordinate, key, side);
                    record[side] = box[index];
                    if (value.at(side).is_string())
                        record["links"][side] = value.at(side).get_ref<const std::string&>().substr(1);
                }
                const auto [left, top, right, bottom] = box;
                if (box != std::array<double, 4>{}) {
                    if (left >= right || top >= bottom)
                        throw std::invalid_argument(std::format("Invalid rectangle of layout group '{}'", key));
                    for (const auto& [x0, y0, x1, y1] : occupied)
                        if (left < x1 - LayoutTolerance && x0 < right - LayoutTolerance && top < y1 - LayoutTolerance &&
                            y0 < bottom - LayoutTolerance)
                            throw std::invalid_argument(std::format("Overlapping rectangle of layout group '{}'", key));
                    occupied.push_back(box);
                }
                const auto& style = groupObjects.at(key);
                record["tabs"] = style.value("tabs", std::string("standard"));
                record["edge"] = style.value("edge", std::string{});
                record["collapsed"] = style.value("collapsed", json::object());
                rects.push_back(std::move(record));
            }
            result.push_back({{"name", name}, {"monitor", monitor}, {"rects", std::move(rects)}});
            continue;
        }
        const auto splits = window.value("splits", json::object());
        const auto& splitObjects = splits.get_ref<const json::object_t&>();
        const auto backgrounds = window.value("backgrounds", std::vector<std::string>{});
        const std::unordered_set<std::string> backgroundNames(backgrounds.begin(), backgrounds.end());
        std::unordered_set<std::string> used;

        const auto resolve = [&](const auto& self, const std::string& key, double weight) -> json {
            if (key.empty() || !std::isfinite(weight) || weight <= 0)
                throw std::invalid_argument(std::format("Invalid area or weight for '{}' in '{}'", key, name));
            if (!used.insert(key).second)
                throw std::invalid_argument(std::format("Repeated layout area '{}' in '{}'", key, name));
            const bool split = splitObjects.contains(key);
            const bool group = groupObjects.contains(key);
            const bool background = backgroundNames.contains(key);
            if (int(split) + int(group) + int(background) != 1)
                throw std::invalid_argument(std::format("Unknown or ambiguous layout area '{}' in '{}'", key, name));
            if (split) {
                const auto& spec = splitObjects.at(key);
                const auto axis = spec.at("axis").get<std::string>();
                const auto areas = spec.at("areas").get<std::vector<std::string>>();
                const auto weights = spec.value("weights", std::vector<double>(areas.size(), 1));
                if ((axis != "rows" && axis != "columns") || areas.empty() || weights.size() != areas.size())
                    throw std::invalid_argument(std::format("Invalid split '{}' in '{}'", key, name));
                auto children = json::array();
                double total = 0;
                for (size_t index = 0; index < areas.size(); ++index) {
                    children.push_back(self(self, areas[index], weights[index]));
                    total += weights[index];
                }
                if (!std::isfinite(total))
                    throw std::invalid_argument(std::format("Layout weights overflow in split '{}'", key));
                return {{"axis", axis}, {"weight", weight}, {"children", std::move(children)}};
            }
            if (background) return {{"background", true}, {"weight", weight}};
            if (!placedGroups.insert(key).second)
                throw std::invalid_argument(std::format("Layout group '{}' belongs to more than one window", key));
            const auto& style = groupObjects.at(key);
            return {{"group", key},
                    {"weight", weight},
                    {"tabs", style.value("tabs", std::string("standard"))},
                    {"edge", style.value("edge", std::string{})}};
        };

        result.push_back({{"name", name},
                          {"monitor", monitor},
                          {"root", resolve(resolve, window.at("root").get<std::string>(), 1)}});
    }
    return {{"windows", std::move(result)}};
}

json captureLayout(const json& preset, const json& windows, const json& groups) {
    auto savedWindows = json::object();
    auto savedGroups = json::object();
    auto monitor = [&](const auto& name) {
        if (!preset.is_null())
            for (const auto& window : preset.at("windows"))
                if (window.at("name") == name) return window.at("monitor").template get<std::string>();
        return std::string("primary");
    };
    for (const auto& window : windows) {
        const auto name = window.at("name").get<std::string>();
        savedWindows[name] = {{"monitor", monitor(name)}, {"rects", json::object()}};
    }
    for (const auto& group : groups) {
        const auto name = group.at("name").get<std::string>();
        const auto window = group.at("window").get<std::string>();
        auto& box = savedWindows.at(window).at("rects")[name];
        const auto links = group.value("links", json::object());
        for (const auto side : GroupSides)
            box[side] = links.contains(side) ? json("&" + links.at(side).get<std::string>()) : group.at(side);
        auto style = json{{"tabs", group.at("tabs")}, {"edge", group.at("edge")}};
        if (!group.at("collapsed").empty()) style["collapsed"] = group.at("collapsed");
        savedGroups[name] = std::move(style);
    }
    return {
        {"Wgui", {{"layout", {{"LayoutWindow", std::move(savedWindows)}, {"LayoutGroup", std::move(savedGroups)}}}}}};
}

}
