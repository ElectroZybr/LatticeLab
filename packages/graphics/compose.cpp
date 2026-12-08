#include <string>
#include <string_view>

#include <glm/vec3.hpp>
#include <Lattice/Composition.hpp>
#include <lattice-tools/TypeName.hpp>
#include <actions/InputTargetAPI.hpp>
#include <boundaries/BoundarySource.hpp>
#include <graphics/objects/Camera.hpp>
#include <graphics/objects/Light.hpp>
#include <graphics/objects/MeshObject.hpp>
#include <graphics/objects/Spheres.hpp>
#include <graphics/LightingModel.hpp>
#include <graphics/Material.hpp>
#include <graphics/Render.hpp>
#include <graphics/Scene.hpp>
#include <graphics/renderers/ImpostorSpheres.hpp>
#include <graphics/renderers/ShadedMesh.hpp>
#include <graphics/BoundaryMesher.hpp>
#include <graphics/TransformMode.hpp>
#include <graphics/Viewport.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <shell/WindowAPI.hpp>
#include <data/FieldInput.hpp>
#include <format>
#include <transfer/Input.hpp>

namespace {

// Input of any camera controller, declared once on TransformController.
template<class T>
Lattice::ObjectBuild<T> exportControls(Lattice::ObjectBuild<T> controller) {
    controller.param("look", &TransformController::look);
    controller.param("zoom", &TransformController::zoom);
    controller.param("pan", &TransformController::pan);
    controller.param("move", &TransformController::move);
    controller.param("rotationSpeed", &TransformController::rotationSpeed).range(0.05f, 20.0f).unit("ratio");
    controller.action("forward", [](TransformController& self) { self.move.z += 1; });
    controller.action("backward", [](TransformController& self) { self.move.z -= 1; });
    controller.action("left", [](TransformController& self) { self.move.x -= 1; });
    controller.action("right", [](TransformController& self) { self.move.x += 1; });
    controller.action("up", [](TransformController& self) { self.move.y += 1; });
    controller.action("down", [](TransformController& self) { self.move.y -= 1; });
    return controller;
}

// Every controller variant is built the same way, on the slot node itself; the scene that
// owns the slot gives it the camera of the viewport under the cursor. Shared: a frame of the
// scene, in another branch, makes it its input target.
template<class Controller>
auto composeController(NodeBuild& slot) {
    return exportControls(slot.constructShared<Controller, TransformController, InputTargetAPI>());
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
    mesh.param("surface", style.surface).choices({"shaded", "flat", "none"});
    mesh.param("fillColor", style.fillColor);
    mesh.param("edges", style.edges);
    mesh.param("edgeMode", style.edgeMode).choices({"visible", "hidden-dashed", "hidden-solid"});
    mesh.param("edgeColor", style.edgeColor);
    mesh.param("edgeWidth", style.edgeWidth).range(0.1f, 16.0f).unit("px");
    mesh.param("dashLength", style.dashLength).unit("px");
    mesh.param("triangles", style.triangles);
    mesh.param("triangleColor", style.triangleColor);
    mesh.param("triangleWidth", style.triangleWidth).range(0.1f, 16.0f).unit("px");
    mesh.param("creaseAngle", style.creaseAngle).range(0.0f, 180.0f).unit("deg");
    mesh.param("cullBack", style.cullBack);
    mesh.param("xray", style.xray);
    mesh.param("xrayOpacity", style.xrayOpacity).range(0.05f, 1.0f).unit("ratio");
}

// Renderers on the slot of a scene object: built on the layout of its scene; their programs
// are built on the first draw.
auto composeImpostorSpheres(NodeBuild& slot) {
    return slot.construct<ImpostorSpheres, SphereRenderer>(slot.owner<Scene>()->layout());
}

auto composeShadedMesh(NodeBuild& slot) {
    return slot.construct<ShadedMesh, MeshRenderer>(slot.owner<Scene>()->layout());
}

// The lighting model of a scene (its `lighting` slot).
auto composeBlinnPhong(NodeBuild& slot) { return slot.construct<BlinnPhong, LightingModel>(); }

// A version of a source in a domain (Transfer::Input, Data::FieldInput), followed while the
// input lives; closed when it retires, destroyed once drained and released by the draws that used it.
template<class In, class... Args>
Lattice::ObjectBuild<In> input(NodeBuild& node, std::string_view name, Args&&... args) {
    auto in = node.emplace<In>(name, std::forward<Args>(args)...);
    in.onRetire([](In& self) { self.close(); });
    in.readyToDestroy([](const In& self) { return self.idle(); });
    return in;
}

// A material of the scenes: a candidate every object chooses from by its `material`
// parameter (the scene's choice is the default). Edits show at once.
auto composeMaterial(NodeBuild& node) {
    auto material = node.constructShared<Material>();
    material.param("color", &Material::color);
    material.param("opacity", &Material::opacity).range(0.0f, 1.0f).unit("ratio");
    material.param("emission", &Material::emission);
    material.param("specular", material->params.x);
    material.param("shininess", material->params.y).range(1.0f, 4096.0f);
    return material;
}

// A value of the spheres bound to a column by name: refused, with the columns there are,
// when it does not resolve.
void bindParam(Lattice::ObjectBuild<Spheres>& spheres, std::string_view name, std::string Spheres::* member,
               Spheres::Value value) {
    spheres.param(name, member, [value](Spheres& self, const std::string& spec) -> Lattice::ParamResult {
        if (const auto error = self.bind(value, spec)) return Lattice::reject(Lattice::ParamError::Invalid, *error);
        return {};
    });
}

// Spheres of the particles the tree publishes (ParticleSourceAPI): the published fields of
// their parts and the kinds they index, on the GPU, drawn part by part. Center, kind, radius and color are
// columns chosen by name; the surface is the chosen material; how they are drawn — the
// renderer slot. Without a source of particles there is nothing to build.
auto composeSpheres(NodeBuild& node) {
    auto source = node.mount<ParticleDynamics::ParticleSourceAPI>().ref();
    auto gpu = node.mount<Machine::GpuDevice>().ref();
    // A version of every published field of every part, delivered to the GPU.
    auto& published = source->particles();
    std::vector<Spheres::Part> parts(published.table().count());
    for (size_t part = 0; part < parts.size(); ++part)
        for (const auto field : published.fields())
            parts[part].push_back(input<Data::FieldInput>(node,
                                                          std::format("{}.{}", published.table().name(field), part),
                                                          published, field, part, gpu->memory())
                                      .get());
    Data::FieldInput* kinds = nullptr;
    if (auto* table = source->kinds())
        kinds = input<Data::FieldInput>(node, "kinds", *table, table->fields().front(), 0, gpu->memory()).get();
    node.focus<Material>();
    node.addSlot<SphereRenderer>("renderer");
    auto spheres = node.construct<Spheres, SceneObject>(std::move(parts), kinds);
    bindParam(spheres, "x", &Spheres::x, Spheres::Value::X);
    bindParam(spheres, "y", &Spheres::y, Spheres::Value::Y);
    bindParam(spheres, "z", &Spheres::z, Spheres::Value::Z);
    bindParam(spheres, "kind", &Spheres::kind, Spheres::Value::Kind);
    bindParam(spheres, "radius", &Spheres::radius, Spheres::Value::Radius);
    bindParam(spheres, "color", &Spheres::color, Spheres::Value::Color);
    spheres.param("radiusScale", spheres->radiusScale()).range(1e-4f, 1e4f).unit("ratio");
    return spheres;
}

// The walls of the boundaries the tree publishes (BoundarySourceAPI): their blocks in host memory, a mesh, the
// generator of its surface and geometric frame, a mesh object and its renderer.
auto composeWalls(NodeBuild& node) {
    auto boundaries = node.mount<Boundaries::BoundarySourceAPI>().ref();
    auto host = node.mount<Machine::CpuDevice>().ref();
    auto gpu = node.mount<Machine::GpuDevice>().ref();
    auto published = input<Transfer::Input>(node, "boundaries", boundaries->boundaries(), host->memory());
    // The generator owns geometric construction; the mesh holds its output, the object draws it.
    auto mesh = node.emplace<GpuMesh>("mesh", gpu->device(), std::string("walls"));
    auto generator = node.emplace<BoundaryMesher>("generator", published.get(), *mesh, 128u);
    generator.param("resolution", &BoundaryMesher::resolution).range(8u, 1024u).unit("count");
    generator.onMaintain([](BoundaryMesher& self) { self.update(); });
    node.focus<Material>();
    node.addSlot<MeshRenderer>("renderer");
    auto walls = node.construct<MeshObject, SceneObject>(mesh);
    exportMesh(walls);
    return walls;
}

// A light of a scene: built here or by the configuration (`[Graphics.main.Light.sun]`).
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

// A camera of a scene: built here or by the configuration (`[Graphics.main.Camera.top]`).
auto composeCamera(NodeBuild& node) {
    auto camera = node.construct<Camera>();
    camera.param("position", camera->transform().position);
    return camera;
}

// A view of the scene that owns it: its camera is its focus among the cameras of the scene
// (the only one when there is no choice).
auto composeViewport(NodeBuild& node) {
    auto viewport = node.construct<Viewport>(node.owner<Scene>());
    node.focus<Camera>();
    return viewport;
}

// The frame of a window (the shell's `window`): a viewport of the scene the window shows,
// built under that scene and removed with the window.
auto composeWindow(NodeBuild& node) {
    auto gpu = node.mount<Machine::GpuDevice>().ref();
    auto scene = node.mount<Scene>().ref();
    auto window = node.require<WindowAPI>("window");
    auto* runtime = scene.runtime();
    const auto sceneNode = scene.id();
    const auto viewportNode =
        runtime->builder.add(sceneNode, runtime->blueprints.resolve("Graphics::Viewport"), "window");
    runtime->dependencies.retain(node.id(), viewportNode);
    auto* viewport = static_cast<Viewport*>(runtime->factory.resolve(viewportNode, runtime->blueprints.id<Viewport>()));

    auto render =
        node.construct<Render, FrameAPI>(gpu->device(), std::make_unique<SurfaceTarget>(gpu->device(), *window.get()));
    // Global: binds resolve from the controller of the scene, which is not under the window.
    node.globalParam("cursor", render->cursor()).unit("px");
    render->setViewports({viewport});
    render.onRetire([runtime, sceneNode, viewportNode](Render&) {
        if (runtime->registry.require(sceneNode).state == Lattice::NodeState::Active &&
            runtime->registry.get(viewportNode))
            runtime->builder.del(sceneNode, viewportNode);
    });
    // Input target of this window: the controller of the scene under the cursor. It stays
    // on the last one when the cursor leaves every viewport.
    render->onHover([active = node.focus<InputTargetAPI>()](Viewport* viewport) mutable {
        if (viewport && viewport->scene().controller) active.set(viewport->scene().controller);
    });
    return render;
}

}

// A scene: its objects, lights and cameras are children, put there by code or by the
// configuration (`config/Scene.toml`). Frames of it are drawn by whoever asks for them —
// a window (`Graphics::WindowFrame`) or a panel — through viewports built under it.
constinit const Lattice::Implementation implementations[] = {
    controller<FreeCameraController>(),
    controller<OrbitCameraController>(),
    controller<TrackballCameraController>(),
    controller<Camera2DController>(),
    Lattice::implementation<Light, composeLight>("Light"),
    Lattice::implementation<Camera, composeCamera>("Camera"),
    Lattice::implementation<Material, composeMaterial>("Material"),
    Lattice::implementation<Spheres, composeSpheres>("Spheres"),
    Lattice::implementation<MeshObject, composeWalls>("Walls"),
    Lattice::implementation<SphereRenderer, composeImpostorSpheres>("Impostor"),
    Lattice::implementation<MeshRenderer, composeShadedMesh>("Shaded"),
    Lattice::implementation<LightingModel, composeBlinnPhong>("BlinnPhong"),
    Lattice::implementation<Viewport, composeViewport>("Viewport"),
    Lattice::implementation<Render, composeWindow>("WindowFrame"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics",
    .name = "Graphics",
    .description = "3D scene rendering over WebGPU: viewports, cameras, lighting, spheres, meshes, and boundaries",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto gpu = root.mount<Machine::GpuDevice>().ref();
    auto scene = root.constructShared<Scene>(gpu->device());
    scene.param("ambient", &Scene::ambient);
    scene.param("background", &Scene::background); // the palette's `bg` by default: config/scene.toml
    root.addSlot<LightingModel>("lighting");
    root.addSlot<TransformController>("controller");
    // The material objects use unless they choose their own.
    root.focus<Material>();
    // Its cameras, from here or the configuration, are what its viewports choose from; other scenes do not see them.
    root.candidates<Camera>();

    auto camera = root.emplace<Camera>("front");
    camera->setPosition({0.0f, 0.0f, 5.0f});
    camera.param("position", camera->transform().position);
}

// Live wiring with the tree: the scene draws its objects under its lights with the lighting
// model on its slot, and its controller moves cameras; each viewport looks through its
// camera; each object draws its chosen material with the renderer on its slot.
extern "C" void configure(NodeConfigure root) {
    auto* scene = root.self<Scene>();
    scene->layout().setLighting(root.find<LightingModel>("lighting"));
    scene->setObjects(root.children<SceneObject>());
    scene->setLights(root.children<Light>());
    const auto controllers = root.children<TransformController>();
    scene->controller = controllers.empty() ? nullptr : controllers.front();
    for (auto [viewport, node] : root.childNodes<Viewport>()) {
        Camera* camera = nullptr;
        // Several cameras and no choice yet: the viewport draws nothing until one is made.
        try {
            camera = node.focus<Camera>();
        } catch (const Lattice::ExceptionBase&) {}
        viewport->setCamera(camera);
    }
    for (auto [spheres, node] : root.collectNodes<Spheres>()) {
        spheres->setMaterial(node.focus<Material>());
        spheres->setRenderer(node.find<SphereRenderer>("renderer"));
    }
    for (auto [mesh, node] : root.collectNodes<MeshObject>()) {
        mesh->setMaterial(node.focus<Material>());
        mesh->setRenderer(node.find<MeshRenderer>("renderer"));
    }
}
