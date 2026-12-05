#include <Lattice/Composition.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <actions/BindsLoader.hpp>
#include <actions/InputTargetAPI.hpp>
#include <algorithm>
#include <optional>
#include <stdio/FileVariants.hpp>
#include <stdio/IOSubsystem.hpp>
#include <unordered_set>
#include <wgui/Bridge.hpp>
#include <wgui/PageInput.hpp>
#include <wgui/Panel.hpp>
#include <wgui/TitleBarMenu.hpp>
#include <wgui/Workspace.hpp>

struct TitleBar {};
struct TitleBarCategory {};
struct TitleBarGroup {};
struct TitleBarPresentation {
    std::string label;
    std::string locale;
};
struct TitleBarChoice : TitleBarPresentation { std::string value; };
struct TitleBarToggle : TitleBarPresentation { bool value = false; };
struct TitleBarAction : TitleBarPresentation {
    std::string action;
    std::string enabledBy;
    std::string icon;
};
struct TitleBarToggles {
    std::string source;
    std::string locale;
    std::string previousSource;
    std::string scannedSource;
    uint64_t generation = 0;
    size_t exportCount = 0;
};
struct TitleBarPanels { std::string group = "workspace"; };

namespace {
struct PanelCatalog {};

template<class T>
auto composeMenuBranch(NodeBuild& node) {
    return node.construct<T>();
}

template<class T>
auto composeTitleBarParameter(NodeBuild& node) {
    auto parameter = node.construct<T>();
    parameter.param("value", &T::value);
    parameter.param("label", &TitleBarPresentation::label);
    parameter.param("locale", &TitleBarPresentation::locale);
    return parameter;
}

auto composeTitleBarAction(NodeBuild& node) {
    auto button = node.construct<TitleBarAction>();
    button.param("action", &TitleBarAction::action);
    button.param("enabledBy", &TitleBarAction::enabledBy);
    button.param("icon", &TitleBarAction::icon);
    button.param("label", &TitleBarPresentation::label);
    button.param("locale", &TitleBarPresentation::locale);
    return button;
}

void linkDefaultToggle(Lattice::NodeSystem& nodes, Lattice::ExportId value, Lattice::ExportId target,
                       const std::string& path) {
    // The collection supplies the link as configuration. Reset records no user override and keeps the link live.
    auto suppress = nodes.mutations.suppress();
    if (nodes.exports.link(value, target, path)) nodes.exports.reset(value);
}

auto composeTitleBarToggle(NodeBuild& node) {
    auto toggle = composeTitleBarParameter<TitleBarToggle>(node);
    auto& nodes = *toggle.runtime();
    const auto parent = nodes.registry.require(toggle.id()).parent;
    const auto* collection =
        static_cast<const TitleBarToggles*>(nodes.query.resolve(parent, nodes.blueprints.find<TitleBarToggles>()));
    if (collection) {
        const auto source = Wgui::resolveTitleBarNode(Lattice::TreeView{nodes}, toggle.id(), collection->source);
        if (source != Lattice::InvalidNodeId) {
            const std::string name(node.name());
            const auto target = nodes.exports.find(source, name);
            linkDefaultToggle(nodes, nodes.exports.find(toggle.id(), "value"), target, collection->source + "/" + name);
        }
    }
    return toggle;
}

void populateTitleBarToggles(Lattice::NodeSystem& nodes, Lattice::NodeId owner, TitleBarToggles& collection) {
    const auto generation = nodes.registry.lastGeneration();
    const auto exports = nodes.exports.size();
    if (collection.scannedSource == collection.source && collection.generation == generation &&
        collection.exportCount == exports)
        return;
    collection.scannedSource = collection.source;
    collection.generation = generation;
    collection.exportCount = exports;
    const auto source = Wgui::resolveTitleBarNode(Lattice::TreeView{nodes}, owner, collection.source);
    if (source == Lattice::InvalidNodeId) return;
    auto suppress = nodes.mutations.suppress();
    const auto type = nodes.blueprints.id<TitleBarToggle>();
    std::unordered_set<std::string> names;
    for (const auto id : nodes.exports.owned(source)) {
        const auto* parameter = nodes.exports.get(id);
        if (!parameter || parameter->kind != Lattice::ExportKind::Param || !nodes.exports.value(id).is<bool>() ||
            !nodes.exports.rules(id).choices.empty())
            continue;
        const std::string name = parameter->name;
        const auto path = collection.source + "/" + name;
        names.insert(name);
        const auto child = nodes.registry.find(name, owner, type);
        if (child == Lattice::InvalidNodeId) {
            nodes.builder.add(owner, nodes.blueprints.resolve("Wgui::TitleBarToggle"), name);
        } else if (nodes.registry.require(child).state == Lattice::NodeState::Active) {
            const auto value = nodes.exports.find(child, "value");
            const auto* link = nodes.exports.link(value);
            const auto prior = collection.previousSource + "/" + name;
            if (link && link->target != id && (link->name == path || link->name == prior))
                linkDefaultToggle(nodes, value, id, path);
        }
    }
    const auto members = nodes.registry.children(owner);
    for (const auto child : std::vector(members.begin(), members.end())) {
        const auto& node = nodes.registry.require(child);
        if (node.state == Lattice::NodeState::Active && node.type() == type && !names.contains(node.name))
            nodes.builder.del(owner, child);
    }
    collection.previousSource = collection.source;
}

auto composeTitleBarToggles(NodeBuild& node) {
    auto collection = node.construct<TitleBarToggles>();
    collection.param("source", &TitleBarToggles::source);
    collection.param("locale", &TitleBarToggles::locale);
    collection.onMaintain([runtime = collection.runtime(), id = collection.id()](TitleBarToggles& toggles) {
        populateTitleBarToggles(*runtime, id, toggles);
    });
    return collection;
}

auto composeTitleBarPanels(NodeBuild& node) {
    auto panels = node.construct<TitleBarPanels>();
    panels.param("group", &TitleBarPanels::group);
    const auto unavailable = [](Lattice::ActionContext&, const auto&...) {
        throw std::invalid_argument("The panel command has no target");
    };
    const auto show =
        node.action<std::string, std::string, std::string>("show", unavailable, {"kind", "group", "window"});
    const auto add =
        node.action<std::string, std::string, std::string>("add", unavailable, {"kind", "group", "window"});
    const auto del = node.action<std::string, int64_t>("del", unavailable, {"panel", "generation"});
    auto& nodes = *panels.runtime();
    const Lattice::TreeView tree{nodes};
    auto workspace = tree.parent(panels.id());
    while (workspace != Lattice::InvalidNodeId &&
           nodes.exports.find(workspace, "show_panel") == Lattice::InvalidExportId)
        workspace = tree.parent(workspace);
    if (workspace == Lattice::InvalidNodeId) throw std::invalid_argument("Panel commands are outside a Wgui workspace");
    const auto base = tree.path(workspace).substr(tree.path(tree.root(workspace)).size());
    for (const auto& [id, name] :
         {std::pair{show, "show_panel"}, std::pair{add, "open_panel"}, std::pair{del, "close_panel"}})
        if (const auto result = nodes.exports.link(id, nodes.exports.find(workspace, name), base + "/" + name); !result)
            throw std::invalid_argument(result.rejection().message);
    return panels;
}

auto composePanel(NodeBuild& node) {
    auto panel = node.construct<Panel>();
    panel.param("kind", &Panel::kind);
    auto& runtime = *panel.runtime();
    const auto id = node.id();
    runtime.exports.accessor<std::string>(
        id, "group",
        [&runtime, id] {
            const auto& parent = runtime.registry.require(runtime.registry.require(id).parent);
            return parent.type() == runtime.blueprints.id<Group>() ? parent.name : std::string{};
        },
        [&runtime, id](const std::string& name) -> Lattice::ParamResult {
            const auto windowType = runtime.blueprints.id<Window>();
            const auto groupType = runtime.blueprints.id<Group>();
            const auto parent = runtime.registry.require(id).parent;
            const auto& source = runtime.registry.require(parent);
            if (source.type() != groupType)
                return Lattice::reject(Lattice::ParamError::Invalid, "The panel must belong to a group");
            const auto workspace = runtime.registry.require(source.parent).parent;
            for (auto window : runtime.registry.children(workspace)) {
                const auto& owner = runtime.registry.require(window);
                if (owner.type() != windowType || owner.state != Lattice::NodeState::Active) continue;
                for (auto group : runtime.registry.children(window)) {
                    const auto& target = runtime.registry.require(group);
                    if (target.type() != groupType || target.state != Lattice::NodeState::Active || target.name != name)
                        continue;
                    if (group == parent) return {};
                    try {
                        runtime.builder.move(id, group);
                        return {};
                    } catch (const std::exception& error) {
                        return Lattice::reject(Lattice::ParamError::Invalid, error.what());
                    }
                }
            }
            return Lattice::reject(Lattice::ParamError::Invalid, "Unknown group: " + name);
        });
    return panel;
}

auto composeGroup(NodeBuild& node) {
    auto group = node.construct<Group>();
    group.param("active", &Group::active);
    group.param("left", &Group::left).range(0.0, 1.0);
    group.param("top", &Group::top).range(0.0, 1.0);
    group.param("right", &Group::right).range(0.0, 1.0);
    group.param("bottom", &Group::bottom).range(0.0, 1.0);
    group.param("tabs", &Group::tabs).choices({"standard", "icons", "segments", "title", "none"});
    group.param("edge", &Group::edge).choices({"top", "bottom", "left", "right"});
    group.param("collapsed", &Group::collapsed);
    return group;
}

auto composeWindow(NodeBuild& node) {
    auto window = node.construct<Window>();
    window.param("position", &Window::position).setter([target = window.get()](const glm::vec2& pos) {
        target->position = pos;
        target->placed = true;
        return Lattice::ParamResult{};
    });
    window.param("size", &Window::size);
    window.param("state", &Window::state).choices({"normal", "maximized", "fullscreen"});
    window.param("reference", &Window::reference);
    return window;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Panel, composePanel>("Panel"),
    Lattice::implementation<Group, composeGroup>("Group"),
    Lattice::implementation<Window, composeWindow>("Window"),
    Lattice::implementation<TitleBar, composeMenuBranch<TitleBar>>("TitleBar"),
    Lattice::implementation<TitleBarCategory, composeMenuBranch<TitleBarCategory>>("TitleBarCategory"),
    Lattice::implementation<TitleBarGroup, composeMenuBranch<TitleBarGroup>>("TitleBarGroup"),
    Lattice::implementation<TitleBarChoice, composeTitleBarParameter<TitleBarChoice>>("TitleBarChoice"),
    Lattice::implementation<TitleBarToggle, composeTitleBarToggle>("TitleBarToggle"),
    Lattice::implementation<TitleBarAction, composeTitleBarAction>("TitleBarAction"),
    Lattice::implementation<TitleBarToggles, composeTitleBarToggles>("TitleBarToggles"),
    Lattice::implementation<TitleBarPanels, composeTitleBarPanels>("TitleBarPanels"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Wgui",
    .name = "Web GUI",
    .description = "Electron/Vue dockable workspace, WebSocket runtime bridge, layouts, and shared GPU frames",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<IOSubsystem>();

    // The page's keys and mouse drive the exports through the binds, as in the window of Shell.
    auto router = root.emplace<ActionRouter, Lattice::Table>("router", root.exports(), root.id());
    Lattice::exportTable(router);
    router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
    router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
    router.action("remove", &ActionRouter::remove, {"verb"});

    auto input = root.emplace<Wgui::PageInput, InputAPI>("input");
    auto binds = root.emplace<BindsLoader, LoaderAPI>("bindsLoader", router, io.ref());
    binds.action("load", &BindsLoader::loadFile, {"path"});
    root.emplace<FileVariants>(
        "bindsVariants", "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [loader = binds.get()](const std::filesystem::path& file) { return loader->loadPreset(file); },
        FileVariants::Editing{[loader = binds.get()] { return loader->capture(); },
                              [target = router.get()] { return target->changes(); }});

    auto bridge = root.emplace<Wgui::Bridge>("bridge", *io.ref().runtime(), root.id(), router, input);
    bridge->useLocales(*io.ref().get());
    bridge.param("tick_ms", bridge->tickMs);
    bridge.param("peak_ms", bridge->peakMs);
    bridge.onMaintain(&Wgui::Bridge::tick);

    root.emplace<FileVariants>(
        "layoutVariants", "layout", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [target = bridge.get(), files = io.ref().get()](const std::filesystem::path& file) {
            return target->loadLayout(*files, file);
        },
        FileVariants::Editing{[target = bridge.get()] { return target->captureLayout(); },
                              [target = bridge.get()] { return target->layoutChanges(); }});
    root.emplace<PanelCatalog>("catalog");

    auto workspace = root.construct<Wgui::Workspace>(bridge);
    workspace.param("snap_px", bridge->snapPx).setter([view = bridge.get()](int64_t px) {
        return view->setSnapPx(px);
    });
    workspace.runtime()->exports.accessor<std::string>(
        root.id(), "locale", [view = bridge.get()] { return view->locale(); },
        [view = bridge.get()](const std::string& code) { return view->setLocale(code); },
        [view = bridge.get()] { return view->localeChoices(); });
    workspace.action("reload_locales", [view = bridge.get()](Wgui::Workspace&) { view->reloadLocales(); });
    workspace.action("new_window", [view = bridge.get()](Wgui::Workspace&) { view->newWindow(); });
    root.action<std::string, std::string, std::string>(
        "show_panel",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& kind, const std::string& group,
                              const std::string& window) { view->activatePanel(kind, group, window, false); },
        {"kind", "group", "window"});
    root.action<std::string, std::string, std::string>(
        "open_panel",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& kind, const std::string& group,
                              const std::string& window) { view->activatePanel(kind, group, window, true); },
        {"kind", "group", "window"});
    root.action<std::string, int64_t>("close_panel",
                                      [view = bridge.get()](Lattice::ActionContext&, const std::string& name,
                                                            int64_t generation) { view->closePanel(name, generation); },
                                      {"panel", "generation"});
    workspace.service(&Wgui::Workspace::run, &Wgui::Workspace::requestStop);
}

// Binds resolve from the input target (the camera controller of a scene shown here), or from this node while there
// is none or the choice is not made.
extern "C" void configure(NodeConfigure root) {
    Lattice::NodeId target = Lattice::InvalidNodeId;
    try {
        target = root.focusId<InputTargetAPI>();
    } catch (const std::exception&) {}
    root.require<ActionRouter>("router").setTarget(target == Lattice::InvalidNodeId ? root.id() : target);
}
