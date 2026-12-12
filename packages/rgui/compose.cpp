#include <filesystem>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <actions/ActionRouter.hpp>
#include <actions/BindsLoader.hpp>
#include <actions/InputTargetAPI.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <rgui/Host.hpp>
#include <rgui/Stage.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/WelcomeView.hpp>
#include <shell/WindowAPI.hpp>

namespace {

auto composeWindow(NodeBuild& node) {
    auto gpu = node.mount<Machine::GpuDevice>();
    auto host = node.owner<Rgui::Host>();
    node.addSlot<WindowAPI>("native");
    node.addSlot<Rgui::ViewAPI>("content");
    auto native = node.require<WindowAPI>("native");
    auto stage = node.construct<Rgui::Stage>(gpu->device(), *native.get(), host->renderer(), host->session(),
                                             std::string(node.name()));
    stage.param(
        "header", [](const Rgui::Stage& self) { return self.header(); },
        [](Rgui::Stage& self, const bool& enabled) {
            self.setHeader(enabled);
            return Lattice::ParamResult{};
        });
    stage.param(
        "fullscreen", [](const Rgui::Stage& self) { return self.native().fullscreen(); },
        [](Rgui::Stage& self, const bool& enabled) {
            self.native().setFullscreen(enabled);
            return Lattice::ParamResult{};
        });
    stage.param(
        "maximized", [](const Rgui::Stage& self) { return self.native().maximized(); },
        [](Rgui::Stage& self, const bool& enabled) {
            self.native().setMaximized(enabled);
            return Lattice::ParamResult{};
        });
    return stage;
}

void configureWindow(NodeConfigure node) {
    if (auto* stage = node.self<Rgui::Stage>()) stage->setContent(node.find<Rgui::ViewAPI>("content"));
}

auto composeWelcome(NodeBuild& node) { return node.construct<Rgui::WelcomeView, Rgui::ViewAPI>(); }

} // namespace

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Rgui::Stage, composeWindow>("Window", configureWindow),
    Lattice::implementation<Rgui::ViewAPI, composeWelcome>("Welcome"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Rgui",
    .name = "RmlUi Native GUI",
    .description = "In-process native HTML/CSS GUI over RmlUi 6.3 and WebGPU",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<Lattice::DocumentIO>();
    auto gpu = root.mount<Machine::GpuDevice>();

    auto router = root.emplace<ActionRouter, Lattice::Table>("router", root.exports(), root.id());
    Lattice::exportTable(router);
    router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
    router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
    router.action("remove", &ActionRouter::remove, {"verb"});

    auto binds = root.emplace<BindsLoader>("bindsLoader", router, io);
    binds.action("load", &BindsLoader::loadFile, {"path"});
    auto bindsVariants = root.emplace<Lattice::FileVariants>(
        "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [loader = binds.get()](const std::filesystem::path& file) { return loader->loadPreset(file); },
        Lattice::FileVariants::Editing{[loader = binds.get()] { return loader->capture(); },
                                       [target = router.get()] { return target->changes(); }});
    Lattice::exportFileVariants(bindsVariants);

    auto host = root.construct<Rgui::Host>(gpu->device(), router);
    host.service(&Rgui::Host::run, &Rgui::Host::requestStop, ServiceLaunch::Host);

    root.compose("Rgui::Window", "main");
}

extern "C" void configure(NodeConfigure root) {
    root.require<ActionRouter>("router").setTarget(root.focusId<InputTargetAPI>());
    auto* host = root.self<Rgui::Host>();
    host->setStages(root.collect<Rgui::Stage>());
    host->setInputs(root.collect<InputAPI>());
}
