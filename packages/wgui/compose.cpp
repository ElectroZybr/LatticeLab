#include <Lattice/Composition.hpp>
#include <Lattice/kernel/MetaAccess.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <actions/BindsLoader.hpp>
#include <actions/InputTargetAPI.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <optional>
#include <stdexcept>
#include <unordered_set>
#include <wgui/Bridge.hpp>
#include <wgui/PageInput.hpp>
#include <wgui/Panel.hpp>
#include <wgui/Workspace.hpp>

namespace {
struct PanelCatalog {};

Wgui::Bridge::ScreenshotRect parseScreenshotRect(std::string_view text) {
    std::string normalized(text);
    for (char& ch : normalized)
        if (ch == ',') ch = ' ';
    const char* cursor = normalized.c_str();
    std::array<double, 4> values{};
    for (double& out : values) {
        while (*cursor && std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        if (!*cursor) throw std::invalid_argument("Screenshot rect must contain 4 numbers: x,y,width,height");
        char* end = nullptr;
        out = std::strtod(cursor, &end);
        if (end == cursor || !std::isfinite(out))
            throw std::invalid_argument("Screenshot rect must contain finite numbers: x,y,width,height");
        cursor = end;
    }
    while (*cursor && std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
    if (*cursor) throw std::invalid_argument("Screenshot rect accepts only 4 numbers: x,y,width,height");
    if (values[2] <= 0.0 || values[3] <= 0.0)
        throw std::invalid_argument("Screenshot rect width and height must be positive");
    return {values[0], values[1], values[2], values[3]};
}

auto composePanel(NodeBuild& node) {
    auto panel = node.construct<Panel>();
    panel.param("kind", &Panel::kind);
    auto& runtime = Lattice::Meta::system(node);
    const auto id = node.id();
    node.param(
        "group",
        [tree = node.tree(), id] {
            const auto parent = tree.info(tree.parent(id));
            return parent.type == "Group" ? parent.name : std::string{};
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
    group.param("left", &Group::left).range(0.0, 1.0).unit("ratio");
    group.param("top", &Group::top).range(0.0, 1.0).unit("ratio");
    group.param("right", &Group::right).range(0.0, 1.0).unit("ratio");
    group.param("bottom", &Group::bottom).range(0.0, 1.0).unit("ratio");
    group.param("tabs", &Group::tabs).choices({"standard", "icons", "segments", "title", "none"});
    group.param("edge", &Group::edge).choices({"top", "bottom", "left", "right"});
    group.param("collapsed", &Group::collapsed);
    return group;
}

auto composeWindow(NodeBuild& node) {
    auto window = node.construct<Window>();
    window.param("position", &Window::position).unit("px").setter([target = window.get()](const glm::vec2& pos) {
        target->position = pos;
        target->placed = true;
        return Lattice::ParamResult{};
    });
    window.param("size", &Window::size).unit("px");
    window.param("state", &Window::state).choices({"normal", "maximized", "fullscreen"});
    return window;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Panel, composePanel>("Panel"),
    Lattice::implementation<Group, composeGroup>("Group"),
    Lattice::implementation<Window, composeWindow>("Window"),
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
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<Lattice::DocumentIO>();

    // The page's keys and mouse drive the exports through the binds, as in the window of Shell.
    auto router = root.emplace<ActionRouter, Lattice::Table>("router", root.exports(), root.id());
    Lattice::exportTable(router);
    router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
    router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
    router.action("remove", &ActionRouter::remove, {"verb"});

    auto input = root.emplace<Wgui::PageInput, InputAPI>("input");
    auto binds = root.emplace<BindsLoader>("bindsLoader", router, io);
    binds.action("load", &BindsLoader::loadFile, {"path"});
    auto bindsVariants = root.emplace<Lattice::FileVariants>(
        "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [loader = binds.get()](const std::filesystem::path& file) { return loader->loadPreset(file); },
        Lattice::FileVariants::Editing{[loader = binds.get()] { return loader->capture(); },
                                       [target = router.get()] { return target->changes(); }});
    Lattice::exportFileVariants(bindsVariants);

    auto bridge = root.emplace<Wgui::Bridge>("bridge", Lattice::Meta::system(root), root.id(), router, input);
    bridge->useLocales(*io.get());
    bridge->useBars(*io.get());
    bridge->useIcons();
    bridge.param("tick_ms", bridge->tickMs).unit("ms").locked();
    bridge.param("peak_ms", bridge->peakMs).unit("ms").locked();
    bridge.onMaintain(&Wgui::Bridge::tick);

    auto layoutVariants = root.emplace<Lattice::FileVariants>(
        "layout", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [target = bridge.get(), files = io.get()](const std::filesystem::path& file) {
            return target->loadLayout(*files, file);
        },
        Lattice::FileVariants::Editing{[target = bridge.get()] { return target->captureLayout(); },
                                       [target = bridge.get()] { return target->layoutChanges(); }});
    Lattice::exportFileVariants(layoutVariants);
    root.emplace<PanelCatalog>("catalog");

    auto workspace = root.construct<Wgui::Workspace>(bridge);
    workspace.param("snap_px", bridge->snapPx).unit("px").setter([view = bridge.get()](int64_t px) {
        return view->setSnapPx(px);
    });
    root.param(
        "locale", [view = bridge.get()] { return view->locale(); },
        [view = bridge.get()](const std::string& code) { return view->setLocale(code); },
        [view = bridge.get()] { return view->localeChoices(); });
    root.param(
        "selected", [view = bridge.get()] { return view->selectedNode(); },
        [view = bridge.get()](int64_t id) { return view->setSelected(id); });
    root.param("selected_path", [view = bridge.get()] { return view->selectedPath(); });
    workspace.action("reload_locales", [view = bridge.get()](Wgui::Workspace&) { view->reloadLocales(); });
    workspace.action("reload_bars", [view = bridge.get()](Wgui::Workspace&) { view->reloadBars(); });
    workspace.action("reload_icons", [view = bridge.get()](Wgui::Workspace&) { view->reloadIcons(); });
    workspace.action("new_window", [view = bridge.get()](Wgui::Workspace&) { view->newWindow(); });
    root.action<std::string>("minimize_window",
                             [view = bridge.get()](Lattice::ActionContext&, const std::string& window) {
                                 view->windowCommand(window, "minimize");
                             },
                             {"window"});
    root.action<std::string>("maximize_window",
                             [view = bridge.get()](Lattice::ActionContext&, const std::string& window) {
                                 view->windowCommand(window, "maximize");
                             },
                             {"window"});
    root.action<std::string>("close_window",
                             [view = bridge.get()](Lattice::ActionContext&, const std::string& window) {
                                 view->windowCommand(window, "close");
                             },
                             {"window"});
    root.action<std::string, std::string, std::string>(
        "show_panel",
        [view = bridge.get()](Lattice::ActionContext& context, const std::string& kind, const std::string& group,
                              const std::string& window) {
            context.emit(Lattice::Value{view->activatePanel(kind, group, window, false)});
        },
        {"kind", "group", "window"});
    root.action<std::string, std::string, std::string>(
        "open_panel",
        [view = bridge.get()](Lattice::ActionContext& context, const std::string& kind, const std::string& group,
                              const std::string& window) {
            context.emit(Lattice::Value{view->activatePanel(kind, group, window, true)});
        },
        {"kind", "group", "window"});
    root.action<std::string, int64_t>("close_panel",
                                      [view = bridge.get()](Lattice::ActionContext&, const std::string& name,
                                                            int64_t generation) { view->closePanel(name, generation); },
                                      {"panel", "generation"});
    root.action<std::string, std::string, std::string, std::string>(
        "add_panel",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& name, const std::string& kind,
                              const std::string& group,
                              const std::string& window) { view->addPanel(name, kind, group, window); },
        {"name", "kind", "group", "window"});
    root.action<std::string>(
        "remove_panel",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& name) { view->removePanel(name); }, {"name"});
    root.action<Lattice::Value>(
        "arrange", [view = bridge.get()](Lattice::ActionContext&, const Lattice::Value& spec) { view->arrange(spec); },
        {"spec"});
    root.action<Lattice::Value>("fold_boundary",
                                [view = bridge.get()](Lattice::ActionContext& context, const Lattice::Value& spec) {
                                    context.emit(view->foldBoundary(spec));
                                },
                                {"spec"});
    root.action<std::string, std::string, int64_t, int64_t>(
        "toggle_fold",
        [view = bridge.get()](Lattice::ActionContext& context, const std::string& group, const std::string& side,
                              int64_t layoutEdits, int64_t layoutRevision) {
            context.emit(Lattice::Value{view->toggleFold(group, side, layoutEdits, layoutRevision)});
        },
        {"group", "side", "layout_edits", "layout_revision"});
    root.action<int64_t, int64_t, double, std::optional<std::string>>(
        "snap_boundary",
        [view = bridge.get()](Lattice::ActionContext& context, int64_t id, int64_t source, double value,
                              std::optional<std::string> gesture) {
            context.emit(Lattice::Value{view->snapBoundary(id, source, value, gesture.value_or(std::string{}))});
        },
        {"id", "source", "value", "gesture"});
    root.action<std::string, Lattice::Value, std::optional<int64_t>, std::optional<Lattice::Value>>(
        "window_state",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& name, const Lattice::Value& state,
                              std::optional<int64_t> revision, std::optional<Lattice::Value> groupMinimum) {
            view->reportWindowState(name, state, revision, groupMinimum);
        },
        {"name", "state", "revision", "group_minimum"});
    root.action<std::string>(
        "remove_window",
        [view = bridge.get()](Lattice::ActionContext&, const std::string& name) { view->removeWindow(name); },
        {"name"});
    root.action<std::string, std::optional<std::string>, std::optional<std::string>>(
        "screenshot",
        [view = bridge.get()](Lattice::ActionContext& context, const std::string& path,
                              std::optional<std::string> target, std::optional<std::string> rect) {
            std::optional<Wgui::Bridge::ScreenshotRect> parsedRect;
            if (rect && !rect->empty()) parsedRect = parseScreenshotRect(*rect);
            const auto saved = view->screenshot(path, std::move(target), parsedRect);
            context.emit(Lattice::Value{std::format("Saved {}x{} to {}", saved.width, saved.height, saved.path)});
        },
        {"path", "target", "rect"});
    workspace.service(&Wgui::Workspace::run, &Wgui::Workspace::requestStop, ServiceLaunch::Host);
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
