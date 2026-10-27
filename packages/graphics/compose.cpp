#include <string>
#include <string_view>

#include <glm/vec3.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/tools/TypeName.hpp>
#include <actions/InputTargetAPI.hpp>
#include <boundaries/BoundarySource.hpp>
#include <graphics/objects/Camera.hpp>
#include <graphics/objects/Light.hpp>
#include <graphics/objects/MeshObject.hpp>
#include <graphics/objects/Spheres.hpp>
#include <graphics/Palette.hpp>
#include <graphics/Render.hpp>
#include <graphics/renderers/ImpostorSpheres.hpp>
#include <graphics/renderers/ShadedMesh.hpp>
#include <graphics/SdfMesh.hpp>
#include <graphics/TransformMode.hpp>
#include <graphics/Viewport.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <shell/WindowAPI.hpp>
#include <transfer/Input.hpp>

namespace {

// Input of any camera controller, declared once on TransformController.
template<class T>
Lattice::ObjectBuild<T> exportControls(Lattice::ObjectBuild<T> controller) {
    controller.param("look", &TransformController::look);
    controller.param("zoom", &TransformController::zoom);
    controller.param("pan", &TransformController::pan);
    controller.param("move", &TransformController::move);
    controller.action("forward", [](TransformController& self) { self.move.z += 1; });
    controller.action("backward", [](TransformController& self) { self.move.z -= 1; });
    controller.action("left", [](TransformController& self) { self.move.x -= 1; });
    controller.action("right", [](TransformController& self) { self.move.x += 1; });
    controller.action("up", [](TransformController& self) { self.move.y += 1; });
    controller.action("down", [](TransformController& self) { self.move.y -= 1; });
    return controller;
}

// Every controller variant is built the same way, on the slot node itself; the controller
// belongs to the viewport that owns the slot.
template<class Controller>
auto composeController(NodeBuild& slot) {
    return exportControls(slot.construct<Controller, TransformController, InputTargetAPI>(
        slot.require<Camera>("camera"), slot.owner<Viewport>()));
}

/// A variant of the `controller` slot, named after its type: FreeCameraController → FreeCamera.
template<class Controller>
constexpr Lattice::Implementation controller() {
    constexpr std::string_view type = Lattice::typeName<Controller>();
    constexpr auto colon = type.rfind(':');
    constexpr auto name = type.substr(colon == std::string_view::npos ? 0 : colon + 1);
    constexpr std::string_view suffix = "Controller";
    return Lattice::implementation<TransformController, composeController<Controller>>(
        name.ends_with(suffix) ? name.substr(0, name.size() - suffix.size()) : name);
}

void exportMesh(Lattice::ObjectBuild<MeshObject>& mesh) {
    auto& style = mesh->style;
    mesh.param("display", style.display)
        .choices({"shaded", "shaded-edges", "hidden-removed", "hidden-visible", "wireframe"});
    mesh.param("color", style.color);
    mesh.param("opacity", style.opacity).range(0.0f, 1.0f);
    mesh.param("specular", style.specular);
    mesh.param("shininess", style.shininess);
    mesh.param("cullBack", style.cullBack);
    mesh.param("fillColor", style.fillColor);
    mesh.param("edgeColor", style.edgeColor);
    mesh.param("edgeWidth", style.edgeWidth).range(0.1f, 16.0f);
    mesh.param("hiddenColor", style.hiddenColor);
    mesh.param("hiddenWidth", style.hiddenWidth).range(0.1f, 16.0f);
    mesh.param("dashLength", style.dashLength);
    mesh.param("creaseAngle", style.creaseAngle).range(0.0f, 180.0f);
    mesh.param("triangles", style.triangles);
    mesh.param("triangleColor", style.triangleColor);
    mesh.param("triangleWidth", style.triangleWidth).range(0.1f, 16.0f);
}

// Renderers on the slot of a scene object: built on the layout of the render that owns
// it; their programs are built on the first draw.
auto composeImpostorSpheres(NodeBuild& slot) {
    return slot.construct<ImpostorSpheres, SphereRenderer>(slot.owner<Render>()->layout());
}

auto composeShadedMesh(NodeBuild& slot) {
    return slot.construct<ShadedMesh, MeshRenderer>(slot.owner<Render>()->layout());
}

// A version of `source` in `domain`, followed while the input lives; closed when it
// retires, destroyed once drained and released by the draws that used it.
Lattice::ObjectBuild<Transfer::Input> input(NodeBuild& node, std::string_view name, Transfer::Source& source,
                                            Transfer::DomainAPI& domain) {
    auto in = node.emplace<Transfer::Input>(name, source, domain);
    in.onRetire([](Transfer::Input& self) { self.close(); });
    in.readyToDestroy([](const Transfer::Input& self) { return self.idle(); });
    return in;
}

// Spheres of the particles the tree publishes (ParticleSourceAPI): their centers and
// kinds on the GPU, a palette of their own and a renderer slot. Without a source of
// particles there is nothing to build.
auto composeSpheres(NodeBuild& node) {
    auto particles = node.mount<ParticleDynamics::ParticleSourceAPI>().ref();
    auto gpu = node.mount<Machine::GpuDevice>().ref();
    auto host = node.mount<Machine::CpuDevice>().ref();
    auto positions = input(node, "positions", particles->positions(), gpu->memory());
    Transfer::Input* kinds = nullptr;
    if (auto* source = particles->kinds()) kinds = input(node, "kinds", *source, gpu->memory()).get();
    auto style = node.emplace<Palette>("style", host->memory().provider());
    style.param("color", &Palette::color, [](Palette& self, const glm::vec3& color) -> Lattice::ParamResult {
        self.color = color;
        self.publish();
        return {};
    });
    style
        .param("radius", &Palette::radius,
               [](Palette& self, const float& radius) -> Lattice::ParamResult {
                   self.radius = radius;
                   self.publish();
                   return {};
               })
        .range(0.001f, 100.0f);
    auto palette = input(node, "palette", style->source(), gpu->memory());
    node.addSlot<SphereRenderer>("renderer");
    return node.construct<Spheres, SceneObject>(positions, kinds, palette);
}

// The walls of the boundaries the tree publishes (BoundarySourceAPI): their blocks in
// host memory, the surface as a mesh built on the GPU, a mesh object and its renderer.
auto composeWalls(NodeBuild& node) {
    auto boundaries = node.mount<Boundaries::BoundarySourceAPI>().ref();
    auto host = node.mount<Machine::CpuDevice>().ref();
    auto gpu = node.mount<Machine::GpuDevice>().ref();
    auto published = input(node, "boundaries", boundaries->boundaries(), host->memory());
    auto mesh = node.emplace<SdfMesh>("mesh", gpu->device(), published.get(), 128u);
    mesh.param("resolution", &SdfMesh::resolution).range(8u, 1024u);
    mesh.onMaintain([](SdfMesh& self) { self.update(); });
    node.addSlot<MeshRenderer>("renderer");
    auto walls = node.construct<MeshObject, SceneObject>(mesh);
    walls->style.color = {0.55f, 0.65f, 0.75f};
    exportMesh(walls);
    return walls;
}

// A light of a scene: built here or by the configuration (`[Shell.render.main.Light.sun]`).
auto composeLight(NodeBuild& node) {
    auto light = node.construct<Light>();
    light.param("color", &Light::color);
    light.param("intensity", &Light::intensity);
    light.param("point", &Light::point);
    light.param("direction", &Light::direction);
    light.param("position", &Light::position);
    light.param("range", &Light::range);
    return light;
}

}

// Render branch of one window: the frame (surface, depth, layout inside) and one empty
// viewport. The window and its input belong to the shell; what a scene shows — spheres,
// walls, lights — are children from the catalog, put there by the configuration.
constinit const Lattice::Implementation implementations[] = {
    controller<FreeCameraController>(),
    controller<OrbitCameraController>(),
    controller<TrackballCameraController>(),
    controller<Camera2DController>(),
    Lattice::implementation<Light, composeLight>("Light"),
    Lattice::implementation<Spheres, composeSpheres>("Spheres"),
    Lattice::implementation<MeshObject, composeWalls>("Walls"),
    Lattice::implementation<SphereRenderer, composeImpostorSpheres>("Impostor"),
    Lattice::implementation<MeshRenderer, composeShadedMesh>("Shaded"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto gpu = root.mount<Machine::GpuDevice>().ref();
    auto render = root.construct<Render, FrameAPI>(gpu->device(), root.require<WindowAPI>("window"));
    render.param("cursor", render->cursor());

    auto main = root.branch("main");
    auto camera = main.emplace<Camera>("camera");
    camera->setPosition({0.0f, 0.0f, 5.0f});
    camera.param("position", camera->transform().position);
    auto view = main.construct<Viewport>(render->layout(), camera);
    view.param("ambient", &Viewport::ambient);
    main.addSlot<TransformController>("controller");

    // Input target of this window: the controller of the viewport under the cursor.
    // It stays on the last one when the cursor leaves every viewport.
    render->onHover([active = root.focus<InputTargetAPI>()](Viewport* viewport) mutable {
        if (viewport && viewport->controller) active.set(viewport->controller);
    });
}

// Live wiring with the tree: Render draws the current viewports; each viewport draws
// its scene objects under its lights and is driven by the controller below it; each
// object draws with the renderer on its slot.
extern "C" void configure(NodeConfigure root) {
    root.self<Render>()->setViewports(root.collect<Viewport>());
    for (auto [viewport, node] : root.collectNodes<Viewport>()) {
        viewport->setObjects(node.children<SceneObject>());
        viewport->setLights(node.children<Light>());
        const auto controllers = node.children<TransformController>();
        if (controllers.size() > 1)
            throw Lattice::Exception<Viewport>("Viewport #{} has {} controllers", node.id(), controllers.size());
        viewport->controller = controllers.empty() ? nullptr : controllers.front();
    }
    for (auto [spheres, node] : root.collectNodes<Spheres>())
        spheres->setRenderer(node.find<SphereRenderer>("renderer"));
    for (auto [mesh, node] : root.collectNodes<MeshObject>()) mesh->setRenderer(node.find<MeshRenderer>("renderer"));
}
