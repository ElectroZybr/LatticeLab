#include <format>

#include <Lattice/Composition.hpp>
#include <graphics-wgui/SceneFrames.hpp>
#include <graphics/Scene.hpp>
#include <wgui/FrameSource.hpp>
#include <wgui/PanelView.hpp>

// The scene of Graphics in the workspace: its web module and the frames Wgui shows through the empty places of a
// window.
namespace {
auto composeScene(NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "scene"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

// Frames of an area of Wgui: a viewport under the scene, named after the source, removed with it. The configuration
// may have restored the viewport with its camera already: then it is taken as it is.
auto composeFrames(NodeBuild& node) {
    auto scene = node.mount<Scene>().ref();
    auto* runtime = scene.runtime();
    const auto sceneNode = scene.id();
    const auto name = std::format("wgui-{}", node.name());
    auto viewportNode = runtime->registry.find(name, sceneNode, runtime->blueprints.id<Viewport>());
    if (viewportNode == Lattice::InvalidNodeId)
        viewportNode = runtime->builder.add(sceneNode, runtime->blueprints.resolve("Graphics::Viewport"), name);
    runtime->dependencies.retain(node.id(), viewportNode);
    auto* viewport = static_cast<Viewport*>(runtime->factory.resolve(viewportNode, runtime->blueprints.id<Viewport>()));

    auto frames = node.construct<SceneFrames, FrameSourceAPI>(scene->layout().device(), *viewport);
    frames.param("delivery", &SceneFrames::delivery).choices({"shared", "copy"});
    frames.param("drawn", &SceneFrames::drawn).unit("frame").locked();
    frames.param("frame_ms", &SceneFrames::frameMs).unit("ms").locked();
    frames.param("fps", &SceneFrames::fps).unit("fps").locked();
    frames.onRetire([runtime, sceneNode, viewportNode](SceneFrames&) {
        if (runtime->registry.require(sceneNode).state == Lattice::NodeState::Active &&
            runtime->registry.get(viewportNode))
            runtime->builder.del(sceneNode, viewportNode);
    });
    frames.readyToDestroy([](const SceneFrames& self) { return self.idle(); });
    return frames;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelView, composeScene>("Scene"),
    Lattice::implementation<FrameSourceAPI, composeFrames>("Frames"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics-wgui",
    .name = "Graphics panels",
    .description = "Wgui scene viewport panels and zero-copy GPU frame streaming for Graphics",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Graphics"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
