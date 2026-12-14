#include <optional>
#include <string>

#include <Lattice/Composition.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/Exception.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <rgui/ExternalTextureAPI.hpp>
#include <rgui/Runtime.hpp>
#include <rgui/Stage.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/WelcomeView.hpp>
#include <rgui/shell/Shell.hpp>
#include <window-manager/FrameAPI.hpp>
#include <window-manager/WindowAPI.hpp>

namespace {

auto composeStage(NodeBuild& node) {
    auto gpu = node.mount<Machine::GpuDevice>();
    auto runtime = node.mount<Rgui::Runtime>();
    auto native = node.require<WindowAPI>("native");
    node.addSlot<Rgui::ViewAPI>("content");
    auto stage = node.construct<Rgui::Stage, FrameAPI>(gpu->device(), native, runtime->renderer(), runtime->session(),
                                                       node.tree().path(node.id()), &runtime->theme(),
                                                       &runtime->textureRevision(), runtime.get());
    stage->setShellServices(Rgui::ShellServices{
        .exports = node.exports(),
        .tree = node.tree(),
        .locales = &runtime->locales(),
        .icons = &runtime->icons(),
    });
    stage.param("header", stage->headerRef()).setter([s = stage.get()](const bool& enabled) {
        s->setHeader(enabled);
        return Lattice::ParamResult{};
    });
    stage.param("tick_ms", [](const Rgui::Stage& self) { return self.metrics().tickMs; });
    stage.param("frame_ms", [](const Rgui::Stage& self) { return self.metrics().frameMs; });
    stage.param("peak_ms", [](const Rgui::Stage& self) { return self.metrics().peakMs; });
    return stage;
}

void configureStage(NodeConfigure node) {
    auto* stage = node.self<Rgui::Stage>();
    if (!stage) return;
    stage->setContent(node.find<Rgui::ViewAPI>("content"));
    stage->syncBar(node.id());
}

auto composeWelcome(NodeBuild& node) { return node.construct<Rgui::WelcomeView, Rgui::ViewAPI>(); }

auto composeExportGroup(NodeBuild& node) {
    node.allowAliases();
    return node.construct<Rgui::ExportGroup>();
}

void takeScreenshot(Rgui::Runtime& rt, const std::string& path, std::optional<std::string> target,
                    std::optional<std::string> rect) {
    auto* stage = rt.primaryStage();
    if (!stage) throw Lattice::Exception<Rgui::Runtime>("no active Rgui stage for screenshot");
    stage->screenshot(path, target ? std::optional<std::string_view>(*target) : std::nullopt,
                      rect ? std::optional<std::string_view>(*rect) : std::nullopt);
}

} // namespace

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<FrameAPI, composeStage>("Frame", configureStage),
    Lattice::implementation<Rgui::ViewAPI, composeWelcome>("Welcome"),
    Lattice::implementation<Rgui::ExportGroup, composeExportGroup>("Group"),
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
    auto gpu = root.mount<Machine::GpuDevice>();
    Lattice::DocumentIO* io = nullptr;
    try {
        io = root.focus<Lattice::DocumentIO>().get();
    } catch (const std::exception&) {}
    auto runtime = root.constructShared<Rgui::Runtime, Rgui::ExternalTextureAPI>(gpu->device(), io);
    runtime->theme().bind(root.tree(), root.exports(), root.tree().root(root.id()));

    runtime.param("selected", &Rgui::Runtime::selected);
    runtime.param(
        "locale", [](const Rgui::Runtime& self) { return self.locales().current(); },
        [](Rgui::Runtime& self, const std::string& code) {
            auto res = self.locales().select(code);
            if (res.ok()) self.locale = self.locales().current();
            return res;
        },
        [](const Rgui::Runtime& self) { return self.locales().choices(); });
    runtime.action("reload_icons", [](Rgui::Runtime& self) { self.icons().reload(); });
    runtime.action("reload_locales", [](Rgui::Runtime& self) {
        self.locales().reload();
        self.locale = self.locales().current();
    });
    runtime.action<std::string, std::optional<std::string>, std::optional<std::string>>(
        "screenshot",
        [](Rgui::Runtime& self, const std::string& path, std::optional<std::string> target,
           std::optional<std::string> rect) { takeScreenshot(self, path, std::move(target), std::move(rect)); },
        {"path", "target", "rect"});
    runtime.action<std::string>("show_panel",
                                [](Rgui::Runtime& self, const std::string& name) { self.selected = name; }, {"panel"});
    runtime.action<std::string>("open_panel",
                                [](Rgui::Runtime& self, const std::string& name) { self.selected = name; }, {"panel"});
    runtime.action<std::string>("close_panel",
                                [](Rgui::Runtime& self, const std::string& name) {
                                    if (self.selected == name) self.selected.clear();
                                },
                                {"panel"});
}
