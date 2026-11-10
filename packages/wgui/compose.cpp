#include <Lattice/Composition.hpp>
#include <actions/BindsLoader.hpp>
#include <actions/InputTargetAPI.hpp>
#include <optional>
#include <stdio/IOSubsystem.hpp>
#include <wgui/Bridge.hpp>
#include <wgui/PageInput.hpp>
#include <wgui/Panel.hpp>
#include <wgui/Workspace.hpp>

namespace {
auto composePanel(NodeBuild& node) {
    auto panel = node.construct<Panel>();
    panel.param("kind", &Panel::kind);
    return panel;
}

auto composeWindow(NodeBuild& node) {
    auto window = node.construct<Window>();
    window.param("x", &Window::x);
    window.param("y", &Window::y);
    window.param("width", &Window::width);
    window.param("height", &Window::height);
    window.param("state", &Window::state).choices({"normal", "maximized", "fullscreen"});
    window.param("grid", &Window::grid);
    window.param("reference", &Window::reference);
    window.param("floating", &Window::floating);
    return window;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Panel, composePanel>("Panel"),
    Lattice::implementation<Window, composeWindow>("Window"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Wgui",
    .name = "Web GUI",
    .version = {0, 1, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<IOSubsystem>();

    // The page's keys and mouse drive the exports through the binds, as in the window of Shell.
    auto router = root.emplace<ActionRouter>("router", root.exports(), root.id());
    auto input = root.emplace<Wgui::PageInput, InputAPI>("input");
    auto binds = root.emplace<BindsLoader, LoaderAPI>("binds", router, io.ref());
    const auto load = binds.action("load", &BindsLoader::loadFile, {"path"});
    // Startup calls load on the composition root; through Exports a retired loader rejects the call.
    root.action<std::optional<std::string>>(
        "load",
        [exports = &binds.runtime()->exports, load](Lattice::ActionContext& context, std::optional<std::string> path) {
            if (path) {
                const Lattice::Value argument{*path};
                exports->invoke(load, context, {&argument, 1});
            } else
                exports->invoke(load, context);
        },
        {"path"});

    auto bridge = root.emplace<Wgui::Bridge>("bridge", *io.ref().runtime(), root.id(), router, input);
    bridge.param("tick_ms", bridge->tickMs);
    bridge.param("peak_ms", bridge->peakMs);
    bridge.onMaintain(&Wgui::Bridge::tick);

    auto workspace = root.construct<Wgui::Workspace>(bridge, io.ref());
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
