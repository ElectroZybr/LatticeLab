#include "Instances.hpp"
#include "Inspector.hpp"
#include "Json.hpp"

#include <algorithm>
#include <format>
#include <json/ValueJson.hpp>

namespace Wgui {
namespace {
using nlohmann::json;

bool isType(const Lattice::TreeNodeInfo& info, std::string_view type) {
    return info.state == Lattice::NodeState::Active &&
           (info.type == type || info.type.ends_with("::" + std::string(type)));
}
}

std::optional<Lattice::NodeId> Instances::child(std::string_view type, std::string_view name) const {
    for (const auto id : rt_.tree.children(owner_)) {
        const auto info = rt_.tree.info(id);
        if (info.name == name && isType(info, type)) return id;
    }
    return std::nullopt;
}

json Instances::list(std::string_view type) const {
    json result = json::array();
    for (const auto id : rt_.tree.children(owner_)) {
        const auto info = rt_.tree.info(id);
        if (!isType(info, type)) continue;
        json entry{{"name", info.name}};
        for (const auto exportId : rt_.exports.owned(id))
            if (const auto value = rt_.exports.value(exportId))
                entry[std::string(rt_.exports.name(exportId))] = Json::toJson(*value);
        result.push_back(std::move(entry));
    }
    return result;
}

// Built from the catalog of this package, the way the configuration builds them after a restart.
void Instances::add(std::string_view type, const std::string& name) const {
    const auto bpName = std::format("Wgui::{}", type);
    if (rt_.control.findBlueprint(bpName) == Lattice::InvalidBlueprintId)
        throw Failure("Invalid", std::format("No implementation of {}", type));
    rt_.control.add(owner_, bpName, name);
}

void Instances::addImplementation(std::string_view blueprint, const std::string& name) const {
    rt_.control.add(owner_, blueprint, name);
}

std::optional<Instances> Instances::under(std::string_view type, const std::string& name) const {
    if (const auto node = child(type, name)) return Instances{rt_, *node};
    return std::nullopt;
}

void Instances::remove(std::string_view type, const std::string& name) const {
    if (const auto node = child(type, name)) rt_.control.remove(*node);
}

void Instances::set(std::string_view type, const std::string& name, const json& params) const {
    const auto node = child(type, name);
    if (!node) throw Failure("NotFound", std::format("No {} '{}'", type, name));
    for (const auto exportId : rt_.exports.owned(*node)) {
        const auto found = params.find(rt_.exports.name(exportId));
        if (found == params.end()) continue;
        const auto shape = rt_.exports.value(exportId);
        const auto converted = shape ? fromJson(*found, *shape) : std::nullopt;
        if (!converted) throw Failure("Type", std::format("Bad value of '{}'", rt_.exports.name(exportId)));
        if (const auto result = rt_.exports.set(rt_.exports.resolveExport(exportId), *converted); !result)
            throw Failure("Invalid", result.rejection().message);
    }
}

}
