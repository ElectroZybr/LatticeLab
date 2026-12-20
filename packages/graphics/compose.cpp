#include <string>
#include <string_view>

#include <glm/vec3.hpp>
#include <Lattice/Composition.hpp>
#include <lattice-tools/TypeName.hpp>
#include <actions/InputTargetAPI.hpp>
#include <data/Publication.hpp>
#include <geometry/ShapeSource.hpp>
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
#include <window-manager/WindowAPI.hpp>
#include <data/FieldInput.hpp>
#include <format>
#include <transfer/Input.hpp>

// A scene: its objects, lights and cameras are children, put there by code or by the
// configuration (`config/Scene.toml`). Frames of it are drawn by whoever asks for them —
// a window (`Graphics::WindowFrame`) or a panel — owning their own viewport.
extern "C" constinit const Lattice::Package lattice_package{
    .id = "Graphics",
    .name = "Graphics",
    .description = "3D scene rendering over WebGPU: viewports, cameras, lighting, spheres, and CSG/SDF meshes",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .autoStart = false,
};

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
auto composeController(Lattice::NodeBuild& slot) {
    return exportControls(slot.construct<Controller, TransformController, InputTargetAPI>().share());
}

/// Register a variant of the `controller` slot, named after its type: FreeCameraController → FreeCamera.
template<class Controller>
void addController(Lattice::PackageBuild& pkg) {
    constexpr std::string_view type = Lattice::typeName<Controller>();
    constexpr auto colon = type.rfind(':');
    constexpr auto name = type.substr(colon == std::string_view::npos ? 0 : colon + 1);
    constexpr std::string_view suffix = "Controller";
    pkg.impl<TransformController, composeController<Controller>>(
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
auto composeImpostorSpheres(Lattice::NodeBuild& slot) {
    return slot.construct<ImpostorSpheres, SphereRenderer>(slot.owner<Scene>()->layout());
}

auto composeShadedMesh(Lattice::NodeBuild& slot) {
    return slot.construct<ShadedMesh, MeshRenderer>(slot.owner<Scene>()->layout());
}

// The lighting model of a scene (its `lighting` slot).
auto composeBlinnPhong(Lattice::NodeBuild& slot) { return slot.construct<BlinnPhong, LightingModel>(); }

// A version of a source in a domain (Transfer::Input, Data::FieldInput), followed while the
// input lives; closed when it retires, destroyed once drained and released by the draws that used it.
template<class In, class... Args>
Lattice::ObjectBuild<In> input(Lattice::NodeBuild& node, std::string_view name, Args&&... args) {
    auto in = node.emplace<In>(name, std::forward<Args>(args)...);
    in.onRetire([](In& self) { self.close(); });
    in.readyToDestroy([](const In& self) { return self.idle(); });
    return in;
}

// A material of the scenes: a candidate every object chooses from by its `material`
// parameter (the scene's choice is the default). Edits show at once.
auto composeMaterial(Lattice::NodeBuild& node) {
    auto material = node.construct<Material>().share();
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
    spheres.param(name, member).setter([value](Spheres& self, const std::string& spec) -> Lattice::ParamResult {
        if (const auto error = self.bind(value, spec)) return Lattice::reject(Lattice::ParamError::Invalid, *error);
        return {};
    });
}

// Spheres of the published tabular data (`Data::PublishedSource`): the published fields of
// their parts and optional lookup table, on the GPU, drawn part by part.
auto composeSpheres(Lattice::NodeBuild& node) {
    auto source = node.mount<Data::PublishedSource>();
    auto gpu = node.mount<Machine::GpuDevice>();
    // A version of every published field of every part, delivered to the GPU.
    auto& published = source->publication();
    std::vector<Spheres::Part> parts(published.table().count());
    for (size_t part = 0; part < parts.size(); ++part)
        for (const auto field : published.fields())
            parts[part].push_back(input<Data::FieldInput>(node,
                                                          std::format("{}.{}", published.table().name(field), part),
                                                          published, field, part, gpu->memory())
                                      .get());
    Data::FieldInput* kinds = nullptr;
    if (auto* table = source->lookup())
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

// The walls of a published CSG/SDF shape (`Geometry::ShapeSourceAPI`): their blocks in host memory, a mesh, the
// generator of its surface and geometric frame, a mesh object and its renderer.
auto composeWalls(Lattice::NodeBuild& node) {
    auto shapes = node.mount<Geometry::ShapeSourceAPI>();
    auto host = node.mount<Machine::CpuDevice>();
    auto gpu = node.mount<Machine::GpuDevice>();
    auto published = input<Transfer::Input>(node, "boundaries", shapes->shape(), host->memory());
    // The generator owns geometric construction; the mesh holds its output, the object draws it.
    auto mesh = node.emplace<GpuMesh>("mesh", gpu->device(), std::string("walls"));
    auto generator = node.emplace<BoundaryMesher>("generator", published.get(), *mesh, 128u);
    generator.onMaintain([](BoundaryMesher& self) { self.update(); });
    generator.param("resolution", &BoundaryMesher::resolution).range(8u, 1024u).unit("count");
    node.focus<Material>();
    node.addSlot<MeshRenderer>("renderer");
    auto walls = node.construct<MeshObject, SceneObject>(mesh);
    exportMesh(walls);
    return walls;
}

// A light of a scene: built here or by the configuration (`[Graphics.main.Light.sun]`).
auto composeLight(Lattice::NodeBuild& node) {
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
auto composeCamera(Lattice::NodeBuild& node) {
    auto camera = node.construct<Camera>();
    camera.param("position", camera->transform().position);
    return camera;
}

// Ambiguous choices are valid before configuration selects one; observing the role triggers reconfigure on set.
template<class T>
T* tryFocus(const Lattice::NodeConfigure& node) {
    try {
        return node.focus<T>();
    } catch (const Lattice::ExceptionBase&) { return nullptr; }
}

void configureSpheres(Lattice::NodeConfigure node) {
    auto* spheres = node.self<Spheres>();
    spheres->setMaterial(tryFocus<Material>(node));
    spheres->setRenderer(node.find<SphereRenderer>("renderer"));
}

void configureWalls(Lattice::NodeConfigure node) {
    auto* mesh = node.self<MeshObject>();
    mesh->setMaterial(tryFocus<Material>(node));
    mesh->setRenderer(node.find<MeshRenderer>("renderer"));
}

// A view of the mounted scene: built inside the frame owner, borrowing the scene's cameras.
auto composeViewport(Lattice::NodeBuild& node) {
    auto scene = node.mount<Scene>();
    node.candidatesFrom<Camera>(scene);
    node.focus<Camera>();
    return node.construct<Viewport>(scene).share();
}

void configureViewport(Lattice::NodeConfigure node) {
    auto* viewport = node.self<Viewport>();
    viewport->setCamera(tryFocus<Camera>(node));
}

// The frame of a window (the shell's `window`): owns a viewport over the mounted scene.
auto composeWindow(Lattice::NodeBuild& node) {
    auto gpu = node.mount<Machine::GpuDevice>();
    auto window = node.require<WindowAPI>("native");
    node.compose("Graphics::Viewport", "viewport");

    auto render =
        node.construct<Render, FrameAPI>(gpu->device(), std::make_unique<SurfaceTarget>(gpu->device(), *window.get()));
    // Global: binds resolve from the controller of the scene, which is not under the window.
    node.param("cursor", render->cursor()).global().unit("px");
    // Input target of this window: the controller of the scene under the cursor. It stays
    // on the last one when the cursor leaves every viewport.
    render->onHover([active = node.focus<InputTargetAPI>()](Viewport* viewport) mutable {
        if (viewport && viewport->scene().controller)
            active.set(static_cast<InputTargetAPI*>(viewport->scene().controller));
    });
    return render;
}

void configureWindow(Lattice::NodeConfigure node) {
    if (auto* render = node.self<Render>()) render->setViewports(node.children<Viewport>());
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    addController<FreeCameraController>(pkg);
    addController<OrbitCameraController>(pkg);
    addController<TrackballCameraController>(pkg);
    addController<Camera2DController>(pkg);
    pkg.impl<Light, composeLight>("Light");
    pkg.impl<Camera, composeCamera>("Camera");
    pkg.impl<Material, composeMaterial>("Material");
    pkg.impl<Spheres, composeSpheres>("Spheres", configureSpheres);
    pkg.impl<MeshObject, composeWalls>("Walls", configureWalls);
    pkg.impl<SphereRenderer, composeImpostorSpheres>("Impostor");
    pkg.impl<MeshRenderer, composeShadedMesh>("Shaded");
    pkg.impl<LightingModel, composeBlinnPhong>("BlinnPhong");
    pkg.impl<Viewport, composeViewport>("Viewport", configureViewport);
    pkg.impl<FrameAPI, composeWindow>("WindowFrame", configureWindow);
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto gpu = root.mount<Machine::GpuDevice>();
    auto scene = root.construct<Scene>(gpu->device()).share();
    scene.param("ambient", &Scene::ambient);
    scene.param("background", &Scene::background); // the palette's `bg` by default: config/scene.toml
    root.addSlot<LightingModel>("lighting");
    root.addSlot<TransformController>("controller");
    // The material objects use unless they choose their own.
    root.focus<Material>();
    // Its cameras, from here or the configuration, are what viewports choose from; other scenes do not see them.
    root.candidates<Camera>();

    auto camera = root.emplace<Camera>("front");
    camera->setPosition({0.0f, 0.0f, 5.0f});
    camera.param("position", camera->transform().position);
}

// Live wiring with the tree: the scene draws its objects under its lights with the lighting
// model on its slot, and its controller moves cameras.
extern "C" void configure(Lattice::NodeConfigure root) {
    auto* scene = root.self<Scene>();
    scene->layout().setLighting(root.find<LightingModel>("lighting"));
    scene->setObjects(root.children<SceneObject>());
    scene->setLights(root.children<Light>());
    const auto controllers = root.children<TransformController>();
    scene->controller = controllers.empty() ? nullptr : controllers.front();
}
