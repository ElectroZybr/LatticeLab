#include <Lattice/Composition.hpp>
#include <actions/InputTargetAPI.hpp>
#include <graphics-rgui/SceneView.hpp>
#include <graphics/Scene.hpp>
#include <graphics/Viewport.hpp>
#include <rgui/ExternalTextureAPI.hpp>
#include <rgui/ViewAPI.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics-rgui",
    .name = "Graphics Rgui panels",
    .description = "Zero-copy WebGPU 3D scene viewport panel for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui"}, {.id = "Graphics"}},
};

namespace {

auto composeScene(Lattice::NodeBuild& node) {
    auto scene = node.mount<Scene>();
    auto textures = node.mount<Rgui::ExternalTextureAPI>();
    node.compose("Graphics::Viewport", "viewport");
    auto viewport = node.require<Viewport>("viewport");
    auto inputFocus = node.focus<InputTargetAPI>();
    return node.construct<GraphicsRgui::SceneView, Rgui::ViewAPI>(scene->layout().device(), *viewport.get(),
                                                                  *textures.get(), std::move(inputFocus));
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<Rgui::ViewAPI, composeScene>("Scene"); }
