#include <Lattice/Composition.hpp>
#include <charconv>
#include <format>

#include "Editor.hpp"

namespace {
using Error = Lattice::Exception<EditorSettings::Profile>;
using namespace Lattice;

auto composeEditor(NodeBuild& node) {
    auto editor = node.construct<EditorSettings::Profile>();
    editor.param("target", &EditorSettings::Profile::target);
    editor.param("step", &EditorSettings::Profile::step).range(0.0, std::numeric_limits<double>::max());
    editor.param("scale", &EditorSettings::Profile::scale).choices({"linear", "log"});
    editor.param("sensitivity", &EditorSettings::Profile::sensitivity).range(0.0, std::numeric_limits<double>::max());
    editor.param("bounds", &EditorSettings::Profile::bounds, &EditorSettings::Profile::setBounds);
    editor.param("unit", &EditorSettings::Profile::unit);
    return editor;
}

constinit const Implementation implementations[] = {
    implementation<EditorSettings::Profile, composeEditor>("Editor"),
};

std::string nodePath(const TreeView& tree, NodeId root, NodeId node) {
    if (node == root) return "/";
    const auto prefix = tree.path(root);
    const auto path = tree.path(node);
    return prefix.empty() ? "/" + path : path.substr(prefix.size());
}

ExportId parameter(NodeSystem& nodes, const TreeView& tree, NodeId root, const std::string& target) {
    if (target.starts_with('#')) {
        ExportId id = InvalidExportId;
        const auto [end, error] = std::from_chars(target.data() + 1, target.data() + target.size(), id);
        if (const auto* entry = nodes.exports.get(id);
            error == std::errc{} && end == target.data() + target.size() && entry && entry->owner != InvalidNodeId)
            return id;
        return InvalidExportId;
    }
    const auto slash = target.rfind('/');
    if (slash == std::string::npos) return InvalidExportId;
    const auto owner = target.substr(0, std::max<size_t>(1, slash));
    for (const auto entry : tree.subtree(root))
        if (nodePath(tree, root, entry.id) == owner) return nodes.exports.find(entry.id, target.substr(slash + 1));
    return InvalidExportId;
}

NodeId profile(NodeSystem& nodes, const TreeView& tree, NodeId root, const std::string& target) {
    NodeId found = InvalidNodeId;
    for (const auto node : tree.children(root)) {
        const auto info = tree.info(node);
        if (info.state != NodeState::Active || info.type != "Profile" || info.implementation != "Editor") continue;
        const auto configured = nodes.exports.find(node, "target");
        const auto value = ExportsView{nodes}.value(configured);
        if (!value || value->get<std::string>() != target) continue;
        if (found != InvalidNodeId) throw Error("multiple editor settings for '{}'", target);
        found = node;
    }
    return found;
}

NodeId createProfile(NodeSystem& nodes, const TreeView& tree, NodeId root, const std::string& target) {
    const auto children = tree.children(root);
    std::string name;
    for (size_t index = 1;; ++index) {
        name = std::format("editor{}", index);
        if (std::ranges::none_of(children, [&](auto child) { return tree.name(child) == name; })) break;
    }
    const auto id = nodes.builder.add(root, nodes.blueprints.resolve("ParamSettings::Editor"), name);
    const auto result = nodes.exports.set(nodes.exports.find(id, "target"), target);
    if (!result) throw Error("editor target: {}", result.rejection().message);
    return id;
}

EditorSettings::Profile readProfile(NodeSystem& nodes, NodeId owner) {
    EditorSettings::Profile result;
    const auto read = [&](std::string_view name) { return ExportsView{nodes}.value(nodes.exports.find(owner, name)); };
    if (const auto value = read("step")) result.step = value->get<double>();
    if (const auto value = read("scale")) result.scale = value->get<std::string>();
    if (const auto value = read("sensitivity")) result.sensitivity = value->get<double>();
    if (const auto value = read("bounds")) result.bounds = value->get<Array>();
    if (const auto value = read("unit")) result.unit = value->get<std::string>();
    return result;
}

Object resolve(NodeSystem& nodes, NodeId branch, const EditorSettings::Profile& defaults, const std::string& target,
               bool create) {
    const TreeView tree{nodes};
    const auto root = tree.root(branch);
    const auto id = parameter(nodes, tree, root, target);
    ExportsView exports{nodes};
    const auto value = exports.value(id);
    if (!value || !(value->is<double>() || value->is<int64_t>() || value->is<glm::vec2>() || value->is<glm::vec3>() ||
                    value->is<glm::vec4>()))
        throw Error("'{}' is not a numeric export", target);
    const auto* entry = nodes.exports.get(id);
    auto path = nodePath(tree, root, entry->owner);
    if (path != "/") path += '/';
    path += entry->name;
    auto owner = profile(nodes, tree, branch, path);
    if (create && owner == InvalidNodeId) owner = createProfile(nodes, tree, branch, path);
    const auto editor = owner == InvalidNodeId ? defaults : readProfile(nodes, owner);
    auto result = editor.resolve(value->is<int64_t>(), exports.rules(id));
    if (owner != InvalidNodeId) result.emplace("owner", static_cast<int64_t>(owner));
    return result;
}
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "ParamSettings",
    .name = "Parameter Settings",
    .description = "Numeric parameter editor settings: slider step, scale, and drag sensitivity profiles",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto defaults = root.construct<EditorSettings::Profile>();
    root.action<std::string, std::optional<bool>>(
        "resolve",
        [runtime = defaults.runtime(), branch = root.id(),
         settings = &*defaults](ActionContext& context, std::string target, std::optional<bool> create) {
            context.emit(resolve(*runtime, branch, *settings, target, create.value_or(false)));
        },
        {"target", "create"});
}
