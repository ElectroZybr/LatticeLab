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

ExportId parameter(const ::ExportsView& exports, const TreeView& tree, NodeId root, const std::string& target) {
    if (target.starts_with('#')) {
        ExportId id = InvalidExportId;
        const auto [end, error] = std::from_chars(target.data() + 1, target.data() + target.size(), id);
        if (error == std::errc{} && end == target.data() + target.size() && exports.owner(id) != InvalidNodeId)
            return id;
        return InvalidExportId;
    }
    const auto slash = target.rfind('/');
    if (slash == std::string::npos) return InvalidExportId;
    const auto owner = target.substr(0, std::max<size_t>(1, slash));
    for (const auto entry : tree.subtree(root))
        if (nodePath(tree, root, entry.id) == owner) return exports.find(entry.id, target.substr(slash + 1));
    return InvalidExportId;
}

NodeId profile(const ::ExportsView& exports, const TreeView& tree, NodeId root, const std::string& target) {
    NodeId found = InvalidNodeId;
    for (const auto node : tree.children(root)) {
        const auto info = tree.info(node);
        if (info.state != NodeState::Active || info.type != "Profile" || info.implementation != "Editor") continue;
        const auto value = exports.value(exports.find(node, "target"));
        if (!value || value->get<std::string>() != target) continue;
        if (found != InvalidNodeId) throw Error("multiple editor settings for '{}'", target);
        found = node;
    }
    return found;
}

NodeId createProfile(const ::ExportsView& exports, const TreeView& tree, NodeId root,
                     const Collection<EditorSettings::Profile>& editors, const std::string& target) {
    const auto children = tree.children(root);
    std::string name;
    for (size_t index = 1;; ++index) {
        name = std::format("editor{}", index);
        if (std::ranges::none_of(children, [&](auto child) { return tree.name(child) == name; })) break;
    }
    const auto id = editors.add(name, "ParamSettings::Editor");
    const auto result = exports.set(exports.resolveExport(exports.find(id, "target")), target);
    if (!result) throw Error("editor target: {}", result.rejection().message);
    return id;
}

EditorSettings::Profile readProfile(const ::ExportsView& exports, NodeId owner) {
    EditorSettings::Profile result;
    const auto read = [&](std::string_view name) { return exports.value(exports.find(owner, name)); };
    if (const auto value = read("step")) result.step = value->get<double>();
    if (const auto value = read("scale")) result.scale = value->get<std::string>();
    if (const auto value = read("sensitivity")) result.sensitivity = value->get<double>();
    if (const auto value = read("bounds")) result.bounds = value->get<Array>();
    if (const auto value = read("unit")) result.unit = value->get<std::string>();
    return result;
}

Object resolve(const ::ExportsView& exports, const TreeView& tree, const Collection<EditorSettings::Profile>& editors,
               NodeId branch, const EditorSettings::Profile& defaults, const std::string& target, bool create) {
    const auto root = tree.root(branch);
    const auto id = parameter(exports, tree, root, target);
    const auto value = exports.value(id);
    if (!value || !(value->is<double>() || value->is<int64_t>() || value->is<glm::vec2>() || value->is<glm::vec3>() ||
                    value->is<glm::vec4>()))
        throw Error("'{}' is not a numeric export", target);
    auto path = nodePath(tree, root, exports.owner(id));
    if (path != "/") path += '/';
    path += exports.name(id);
    auto owner = profile(exports, tree, branch, path);
    if (create && owner == InvalidNodeId) owner = createProfile(exports, tree, branch, editors, path);
    const auto editor = owner == InvalidNodeId ? defaults : readProfile(exports, owner);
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
        [exports = root.exports(), tree = root.tree(), editors = root.collection<EditorSettings::Profile>(),
         branch = root.id(),
         settings = &*defaults](ActionContext& context, std::string target, std::optional<bool> create) {
            context.emit(resolve(exports, tree, editors, branch, *settings, target, create.value_or(false)));
        },
        {"target", "create"});
}
