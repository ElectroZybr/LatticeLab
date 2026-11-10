#include "Instances.hpp"
#include "Inspector.hpp"
#include "Json.hpp"

#include <algorithm>
#include <format>
#include <stdio/Json.hpp>

namespace Wgui {
namespace {
using nlohmann::json;

bool isType(const Lattice::TreeNodeInfo& info, std::string_view type) {
    return info.state == Lattice::NodeState::Active &&
           (info.type == type || info.type.ends_with("::" + std::string(type)));
}
}

std::optional<Lattice::NodeId> Instances::child(std::string_view type, std::string_view name) const {
    for (const auto id : tree_.children(owner_)) {
        const auto info = tree_.info(id);
        if (info.name == name && isType(info, type)) return id;
    }
    return std::nullopt;
}

json Instances::list(std::string_view type) const {
    json result = json::array();
    for (const auto id : tree_.children(owner_)) {
        const auto info = tree_.info(id);
        if (!isType(info, type)) continue;
        json entry{{"name", info.name}};
        for (const auto exportId : exports_.owned(id))
            if (const auto value = exports_.value(exportId))
                entry[std::string(exports_.name(exportId))] = StdIo::toJson(*value);
        result.push_back(std::move(entry));
    }
    return result;
}

// Built from the catalog of this package, the way the configuration builds them after a restart.
void Instances::add(std::string_view type, const std::string& name) const {
    const auto implementation = nodes_.blueprints.find(std::format("Wgui::{}", type));
    if (implementation == Lattice::InvalidBlueprintId)
        throw Failure(json{{"code", "Invalid"}, {"message", std::format("No implementation of {}", type)}});
    nodes_.builder.add(owner_, implementation, name);
}

void Instances::addEach(std::string_view type, Lattice::BlueprintId api) const {
    if (api == Lattice::InvalidBlueprintId) return;
    for (const auto implementation : nodes_.blueprints.implementations(api)) {
        const std::string name(nodes_.blueprints.get(implementation)->namespaceName());
        if (!has(type, name)) nodes_.builder.add(owner_, implementation, name);
    }
}

bool Instances::hasEach(std::string_view type, Lattice::BlueprintId api) const {
    if (api == Lattice::InvalidBlueprintId) return true;
    return std::ranges::all_of(nodes_.blueprints.implementations(api), [&](auto implementation) {
        return has(type, std::string(nodes_.blueprints.get(implementation)->namespaceName()));
    });
}

void Instances::addImplementation(Lattice::BlueprintId implementation, const std::string& name) const {
    nodes_.builder.add(owner_, implementation, name);
}

void* Instances::object(std::string_view type, const std::string& name, Lattice::BlueprintId api) const {
    const auto node = child(type, name);
    return node && api != Lattice::InvalidBlueprintId ? nodes_.factory.resolve(*node, api) : nullptr;
}

std::optional<Instances> Instances::under(std::string_view type, const std::string& name) const {
    if (const auto node = child(type, name)) return Instances{nodes_, *node};
    return std::nullopt;
}

void Instances::remove(std::string_view type, const std::string& name) const {
    if (const auto node = child(type, name)) nodes_.builder.del(owner_, *node);
}

void Instances::set(std::string_view type, const std::string& name, const json& params) const {
    const auto node = child(type, name);
    if (!node) throw Failure(json{{"code", "NotFound"}, {"message", std::format("No {} '{}'", type, name)}});
    for (const auto exportId : exports_.owned(*node)) {
        const auto found = params.find(exports_.name(exportId));
        if (found == params.end()) continue;
        const auto shape = exports_.value(exportId);
        const auto converted = shape ? fromJson(*found, *shape) : std::nullopt;
        if (!converted)
            throw Failure(
                json{{"code", "Type"}, {"message", std::format("Bad value of '{}'", exports_.name(exportId))}});
        if (const auto result = exports_.set(exports_.resolveExport(exportId), *converted); !result)
            throw Failure(json{{"code", "Invalid"}, {"message", result.rejection().message}});
    }
}

}
