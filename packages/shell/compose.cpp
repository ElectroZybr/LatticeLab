#include <string>

#include <Lattice/Composition.hpp>
#include <actions/BindsLoader.hpp>
#include <actions/InputTargetAPI.hpp>
#include <stdio/FileVariants.hpp>
#include <shell/FrameAPI.hpp>
#include <shell/GlfwKeyboard.hpp>
#include <shell/GlfwMouse.hpp>
#include <shell/GlfwWindow.hpp>
#include <shell/Window.hpp>
#include <shell/WindowAPI.hpp>

namespace {

// Window variant: the window owns its input devices.
auto composeGlfwWindow(NodeBuild& slot) {
    auto keyboard = slot.emplace<GlfwKeyboard, InputAPI>("keyboard");
    auto mouse = slot.emplace<GlfwMouse, InputAPI>("mouse");
    return slot.construct<GlfwWindow, WindowAPI>(keyboard, mouse);
}

}

// Application shell: the input router, binds, the window with its input, the
// render branch of the window (Graphics) and the window loop as the host service.
constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<WindowAPI, composeGlfwWindow>("Glfw"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Shell",
    .name = "Shell",
    .description = "Native desktop window (GLFW), input routing, keybindings, and host render loop",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}, {.id = "Graphics", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<IOSubsystem>();
    auto router = root.emplace<ActionRouter, Lattice::Table>("router", root.exports(), root.id());
    Lattice::exportTable(router);
    router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
    router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
    router.action("remove", &ActionRouter::remove, {"verb"});

    auto binds = root.emplace<BindsLoader, LoaderAPI>("bindsLoader", router, io.ref());
    binds.action("load", &BindsLoader::loadFile, {"path"});
    root.emplace<FileVariants>(
        "bindsVariants", "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [loader = binds.get()](const std::filesystem::path& file) { return loader->loadPreset(file); },
        FileVariants::Editing{[loader = binds.get()] { return loader->capture(); },
                              [target = router.get()] { return target->changes(); }});

    root.addSlot<WindowAPI>("window");               // filled from the implementations of WindowAPI
    root.compose("Graphics::WindowFrame", "render"); // the frame of the window: a viewport of the scene

    auto loop = root.construct<WindowSystem>(router);
    loop.service(&WindowSystem::run, &WindowSystem::requestStop, ServiceLaunch::Host);
}

// The loop serves the windows, inputs and frames currently in the shell branch
// (the render branch included); it picks changes up on its next idle().
extern "C" void configure(NodeConfigure root) {
    // Binds resolve from the input target chosen in the frame's branch, or from the
    // frame node itself (its local exports, e.g. the cursor) while none is chosen.
    const auto frames = root.collectNodes<FrameAPI>();
    if (frames.size() > 1)
        throw Lattice::Exception<WindowSystem>(
            "{} frames share one router; input focus between windows is not supported yet", frames.size());
    Lattice::NodeId target = Lattice::InvalidNodeId;
    if (!frames.empty()) {
        target = frames.front().node.focusId<InputTargetAPI>();
        if (target == Lattice::InvalidNodeId) target = frames.front().node.id();
    }
    root.require<ActionRouter>("router").setTarget(target);

    auto* loop = root.self<WindowSystem>();
    loop->setWindows(root.collect<WindowAPI>());
    loop->setInputs(root.collect<InputAPI>());
    loop->setFrames(root.collect<FrameAPI>());
}
