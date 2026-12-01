#include "Inspector.hpp"
#include "Json.hpp"

#include <stdio/Json.hpp>

#include <array>
#include <format>

namespace Wgui {
namespace {
using nlohmann::json;

constexpr std::array StateNames = {"ready", "connecting", "stalled", "lost", "failed", "left", "offline"};
constexpr std::array ErrorCodes = {"Type", "Range", "Choice", "Length", "Invalid", "Link"};

Failure failure(std::string_view code, std::string message) {
    return Failure(json{{"code", code}, {"message", std::move(message)}});
}

json rulesToJson(const Lattice::ParamRules& rules) {
    json result = json::object();
    if (rules.min) result["min"] = *rules.min;
    if (rules.max) result["max"] = *rules.max;
    if (rules.maxLength) result["maxLength"] = *rules.maxLength;
    if (!rules.choices.empty()) {
        result["choices"] = json::array();
        for (const auto& choice : rules.choices) result["choices"].push_back(StdIo::toJson(choice));
    }
    return result;
}

Lattice::ParamResult setRange(const ExportsView& exports, Lattice::ExportId id, const Lattice::Value& shape,
                              const json& settings) {
    const auto& range = settings.at("range");
    if (!range.is_array() || settings.size() != (settings.contains("value") ? 2u : 1u))
        return Lattice::reject(Lattice::ParamError::Type, "expected a range array and an optional value");
    std::optional<Lattice::Value> next;
    if (settings.contains("value")) {
        const auto& value = settings.at("value");
        if (value.is_string() && value.get_ref<const std::string&>().starts_with('&'))
            next = Lattice::Value{value.get<std::string>()};
        else
            next = fromJson(value, shape);
        if (!next) return Lattice::reject(Lattice::ParamError::Type, "value must have the parameter's type");
    }
    if (range.empty()) return exports.resetRange(id, next);
    if (range.size() != 2) return Lattice::reject(Lattice::ParamError::Range, "range requires two endpoints");
    auto min = fromJson(range[0], shape), max = fromJson(range[1], shape);
    if (!min || !max)
        return Lattice::reject(Lattice::ParamError::Type, "range endpoints must have the parameter's type");
    return exports.setRange(id, {std::move(*min), std::move(*max)}, next);
}

void accept(const Lattice::ParamResult& result) {
    if (result) return;
    const auto& rejection = result.rejection();
    throw Failure(json{{"code", ErrorCodes[static_cast<size_t>(rejection.code)]},
                       {"message", rejection.message},
                       {"begin", rejection.begin},
                       {"end", rejection.end},
                       {"expected", rejection.expected}});
}
}

Inspector::Inspector(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId root)
    : exports_(exports), tree_(tree), statuses_(statuses), root_(tree.root(root)) {}

json Inspector::tree() const {
    json nodes = json::array();
    for (const auto& entry : tree_.subtree(root_)) {
        const auto info = tree_.info(entry.id);
        json node{{"id", info.id},
                  {"parent", info.parent},
                  {"depth", entry.depth},
                  {"name", info.name},
                  {"type", info.type},
                  {"implementation", info.implementation},
                  {"retiring", info.state == Lattice::NodeState::Retiring}};
        if (const auto status = statuses_.status(entry.id))
            node["status"] =
                json{{"state", StateNames[static_cast<size_t>(status->state)]}, {"detail", status->detail}};
        nodes.push_back(std::move(node));
    }
    return nodes;
}

json Inspector::pending() const {
    json choices = json::array();
    for (const auto& choice : exports_.pending())
        choices.push_back(json{
            {"branch", choice.branch}, {"param", choice.param}, {"name", choice.name}, {"options", choice.options}});
    return choices;
}

json Inspector::describe(Lattice::ExportId id) const {
    json result{{"id", id}, {"name", exports_.name(id)}};
    if (exports_.kind(id) == Lattice::ExportKind::Param) {
        result["kind"] = "param";
        const auto current = exports_.value(id);
        result["value"] = current ? StdIo::toJson(*current) : json();
        result["type"] = current ? json(typeName(*current)) : json();
        result["rules"] = rulesToJson(exports_.rules(id));
        result["link"] = link(id);
        return result;
    }
    result["kind"] = "action";
    result["required"] = exports_.requiredArguments(id);
    json arguments = json::array();
    const auto types = exports_.argumentTypes(id);
    const auto names = exports_.argumentNames(id);
    for (size_t i = 0; i < types.size(); ++i)
        arguments.push_back(json{{"name", i < names.size() ? names[i] : ""}, {"type", typeName(types[i])}});
    result["arguments"] = std::move(arguments);
    result["link"] = link(id);
    return result;
}

json Inspector::node(Lattice::NodeId id) const {
    if (!tree_.contains(id)) throw failure("NotFound", std::format("No node #{}", id));
    const auto info = tree_.info(id);
    json exports = json::array();
    for (const auto exportId : exports_.owned(id)) exports.push_back(describe(exportId));
    return json{{"id", id},
                {"path", tree_.path(id)},
                {"name", info.name},
                {"type", info.type},
                {"implementation", info.implementation},
                {"exports", std::move(exports)}};
}

json Inspector::link(Lattice::ExportId id) const {
    const auto* found = exports_.link(id);
    if (!found) return nullptr;
    return json{{"name", found->name}, {"broken", found->target == Lattice::InvalidExportId}};
}

json Inspector::value(Lattice::ExportId id) const {
    const auto current = exports_.value(id);
    return current ? StdIo::toJson(*current) : json();
}

Lattice::ResolvedExport Inspector::resolve(Lattice::ExportId id) const {
    const auto resolved = exports_.resolveExport(id);
    if (!resolved) throw failure("NotFound", std::format("No export #{}", id));
    return resolved;
}

void Inspector::set(Lattice::ExportId id, const json& value) const {
    const auto resolved = resolve(id);
    if (!resolved.set) throw failure("Type", "Not a param");
    const auto shape = exports_.value(id);
    if (shape && (shape->is<double>() || shape->is<int64_t>()) && value.is_object() && value.contains("range")) {
        accept(setRange(exports_, id, *shape, value));
        return;
    }
    // `&name` links the param to another export (ExportsView::set): it is not a value of the param's type.
    const bool link = value.is_string() && value.get<std::string>().starts_with('&');
    const auto converted = link    ? std::optional{Lattice::Value{value.get<std::string>()}}
                           : shape ? fromJson(value, *shape)
                                   : std::nullopt;
    if (!converted) throw failure("Type", std::format("Expected {}", shape ? typeName(*shape) : "a value"));
    accept(exports_.set(resolved, *converted));
}

void Inspector::reset(Lattice::ExportId id) const {
    const auto resolved = resolve(id);
    if (!resolved.set) throw failure("Type", "Not a param");
    exports_.reset(resolved);
}

json Inspector::invoke(Lattice::ExportId id, const json& arguments) const {
    const auto resolved = resolve(id);
    if (!resolved.invoke) throw failure("Type", "Not an action");
    if (!arguments.is_array() || arguments.size() < resolved.requiredArguments ||
        arguments.size() > resolved.argumentTypes.size())
        throw failure("Type", std::format("Expected {} to {} arguments", resolved.requiredArguments,
                                          resolved.argumentTypes.size()));
    std::vector<Lattice::Value> values;
    for (size_t i = 0; i < arguments.size(); ++i) {
        auto converted = fromJson(arguments[i], resolved.argumentTypes[i]);
        if (!converted)
            throw failure("Type", std::format("Argument {}: expected {}", i + 1, typeName(resolved.argumentTypes[i])));
        values.push_back(std::move(*converted));
    }
    Lattice::ActionContext context;
    resolved.invoke(resolved.object, context, values);
    json output = json::array();
    for (const auto& item : context.output()) {
        if (const auto* value = std::get_if<Lattice::Value>(&item))
            output.push_back(StdIo::toJson(*value));
        else
            output.push_back(json{{"view", std::get<Lattice::ActionView>(item).type()}});
    }
    return output;
}

}
