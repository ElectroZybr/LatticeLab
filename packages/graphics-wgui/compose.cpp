#include <format>

#include <Lattice/Composition.hpp>
#include <graphics-wgui/SceneFrames.hpp>
#include <graphics/Scene.hpp>
#include <wgui/FrameSource.hpp>
#include <wgui/PanelSet.hpp>

// The scene of Graphics in the workspace: its web module and the frames Wgui shows through the empty places of a
// window.
namespace {
auto composePanels(NodeBuild& node) {
    auto panels = node.construct<PanelSet>(PanelSet{WGUI_PANELS});
    panels.param("web", &PanelSet::web);
    return panels;
}

// Frames of a window of Wgui: a viewport built under the scene, named after the window, removed with the stream.
auto composeFrames(NodeBuild& node) {
    auto scene = node.mount<Scene>().ref();
    auto* runtime = scene.runtime();
    const auto sceneNode = scene.id();
    const auto viewportNode = runtime->builder.add(sceneNode, runtime->blueprints.resolve("Graphics::Viewport"),
                                                   std::format("wgui-{}", node.name()));
    runtime->dependencies.retain(node.id(), viewportNode);
    auto* viewport = static_cast<Viewport*>(runtime->factory.resolve(viewportNode, runtime->blueprints.id<Viewport>()));

    auto frames = node.construct<SceneFrames, FrameSourceAPI>(scene->layout().device(), *viewport);
    frames.param("drawn", &SceneFrames::drawn);
    frames.param("frame_ms", &SceneFrames::frameMs);
    frames.param("fps", &SceneFrames::fps);
    frames.onRetire([runtime, sceneNode, viewportNode](SceneFrames&) {
        if (runtime->registry.require(sceneNode).state == Lattice::NodeState::Active &&
            runtime->registry.get(viewportNode))
            runtime->builder.del(sceneNode, viewportNode);
    });
    frames.readyToDestroy([](const SceneFrames& self) { return self.idle(); });
    return frames;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelSet, composePanels>("Panels"),
    Lattice::implementation<FrameSourceAPI, composeFrames>("Frames"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics-wgui",
    .name = "Graphics panels",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Graphics"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
