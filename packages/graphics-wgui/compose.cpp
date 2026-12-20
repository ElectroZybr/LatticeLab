#include <Lattice/Composition.hpp>
#include <graphics-wgui/SceneFrames.hpp>
#include <graphics/Scene.hpp>
#include <wgui/FrameSource.hpp>
#include <wgui/PanelView.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics-wgui",
    .name = "Graphics panels",
    .description = "Wgui scene viewport panels and zero-copy GPU frame streaming for Graphics",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Graphics"}},
};

namespace {

// The scene of Graphics in the workspace: its web module and the frames Wgui shows through the empty places of a
// window.
auto composeScene(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "scene"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

// Frames of an area of Wgui: owns a viewport over the mounted scene.
auto composeFrames(Lattice::NodeBuild& node) {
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

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<PanelView, composeScene>("Scene");
    pkg.impl<FrameSourceAPI, composeFrames>("Frames");
}
