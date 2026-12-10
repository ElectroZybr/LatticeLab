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

// Frames of an area of Wgui: owns a viewport over the mounted scene.
auto composeFrames(NodeBuild& node) {
    auto scene = node.mount<Scene>();
    node.compose("Graphics::Viewport", "viewport");
    auto viewport = node.require<Viewport>("viewport");

    auto frames = node.construct<SceneFrames, FrameSourceAPI>(scene->layout().device(), viewport);
    frames.param("delivery", &SceneFrames::delivery).choices({"shared", "copy"});
    frames.param("drawn", &SceneFrames::drawn).unit("frame").locked();
    frames.param("frame_ms", &SceneFrames::frameMs).unit("ms").locked();
    frames.param("fps", &SceneFrames::fps).unit("fps").locked();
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
