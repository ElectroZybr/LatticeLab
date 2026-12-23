#include <lattice-test/Tests.hpp>
// Camera math and controllers without GPU; scene resources only when an adapter exists.
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <tuple>
#include <thread>
#include <chrono>
#include <cmath>
#include <iostream>
#include <span>
#include <stdexcept>
#include <geometry/Shape.hpp>
#include <geometry/ShapeSource.hpp>
#include <graphics/objects/Camera.hpp>
#include <graphics/GpuMesh.hpp>
#include <graphics/objects/MeshObject.hpp>
#include <graphics/MeshShapes.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/BoundaryMesher.hpp>
#include <graphics/BrepMesh.hpp>
#include <geometry/Field.hpp>
#include <graphics/LightingModel.hpp>
#include <graphics/RenderLayout.hpp>
#include <graphics/Attribute.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <data/Publication.hpp>
#include <data/Table.hpp>
#include <lattice-tools/Color.hpp>
#include <data/Table.hpp>
#include <graphics/RenderPipeline.hpp>
#include <graphics/objects/Spheres.hpp>
#include <graphics/renderers/ImpostorSpheres.hpp>
#include <graphics/renderers/ShadedMesh.hpp>
#include <tasks/Queue.hpp>
#include <transfer/Input.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer/adapters/Tasks.hpp>
#include <transfer-wgpu/Domain.hpp>
#include <transfer-wgpu/Storage.hpp>
#include <wgpu/ShaderFile.hpp>
#include "TestObject.hpp"
#include <graphics/Scene.hpp>
#include <graphics/FrameCapture.hpp>
#include <graphics/Render.hpp>
#include <graphics/Viewport.hpp>
#include <graphics/TransformMode.hpp>
#include <lattice-tools/Exception.hpp>

namespace {

/// Publishes `values` as one host block into `source`.
template<class T>
Transfer::Stamp publish(Transfer::Source& source, Transfer::StorageProviderAPI& host, std::span<const T> values) {
    auto write = host.allocate({.bytes = values.size_bytes(), .alignment = 16, .schema = 1});
    if (!values.empty()) std::memcpy(Transfer::Cpu::map(write).data(), values.data(), values.size_bytes());
    return source.publish(std::move(write)).stamp();
}

/// Particles: centers and kinds.
struct Particles {
    std::vector<glm::vec3> centers;
    std::vector<uint32_t> kinds;
    void add(glm::vec3 center, uint32_t kind) { centers.push_back(center), kinds.push_back(kind); }
    size_t size() const noexcept { return centers.size(); }
};

/// Domains of a test served as the Nodes package serves them in maintain: deliveries on
/// this thread, GPU completions by serve().
struct Domains {
    explicit Domains(Wgpu::Device& device) : gpu({2}, device, executor, &executor), host({3}, executor, &executor) {
        queue.beginServing();
    }
    ~Domains() {
        gpu.close();
        host.close();
        serveUntil([&] {
            return gpu.drain().status() != Async::Completion::Status::Pending &&
                   host.drain().status() != Async::Completion::Status::Pending;
        });
        queue.endServing();
    }

    void serve() { gpu.serve(); }

    template<class Done>
    void serveUntil(Done done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            serve();
            std::this_thread::yield();
        }
        REQUIRE(done(), "domains deliver without a blocking wait");
    }

    Tasks::Queue queue;
    Transfer::Tasks::Executor executor{queue};
    Transfer::Wgpu::Domain gpu;
    Transfer::Cpu::Domain host;
};

TEST(Graphics_cameraProjectsCenterRayForward, Lattice::Fixture) {
    Camera camera;
    camera.setPosition({0, 0, 2});
    const Ray ray = camera.screenRay({640, 360}, {1280, 720});
    REQUIRE((std::abs(ray.direction.z + 1.0f) < 1e-3f), "center ray looks down -Z");
    const glm::vec3 hit = camera.screenToPlane({640, 360}, {1280, 720});
    REQUIRE((glm::length(hit) < 1e-3f), "center hits the origin plane");
}

TEST(Graphics_freeControllerConsumesInput, Lattice::Fixture) {
    Camera camera;
    ViewportArea viewport;
    viewport.place({1280, 720});
    FreeCameraController controller;
    controller.attach(&camera, &viewport);
    controller.move = {0, 0, 1};
    TransformController& generic = controller;
    generic.update();
    REQUIRE((camera.transform().position.z < 0.0f), "moved forward along -Z");
    REQUIRE((controller.move == glm::vec3{}), "input is consumed per frame");
    generic.update();
    const float moved = camera.transform().position.z;
    REQUIRE((moved > -0.2f), "a second update in the same frame does not move it again");
    Camera other;
    controller.attach(&other, &viewport);
    controller.move = {0, 0, 1};
    generic.update();
    REQUIRE((other.transform().position.z < 0.0f && camera.transform().position.z == moved),
            "attached to another camera, it moves that one only");
}

TEST(Graphics_panFollowsTheCursor, Lattice::Fixture) {
    Camera camera;
    camera.setPosition({0, 0, 5});
    ViewportArea viewport;
    viewport.place({800, 600}); // not the default size: the pan measures the real one
    viewport.hover(glm::vec2{400, 300});
    Camera2DController controller;
    controller.attach(&camera, &viewport);
    const glm::vec3 grabbed = camera.screenToPlane({400, 300}, {800, 600});
    controller.pan = {100, -40};
    controller.update();
    const glm::vec3 under = camera.screenToPlane({500, 260}, {800, 600});
    REQUIRE((glm::length(under - grabbed) < 1e-3f), "the grabbed point stays under the cursor, pixel for pixel");
}

TEST(Graphics_viewportHitTestAndLocalCursor, Lattice::Fixture) {
    ViewportArea panel;
    panel.setPosition({100, 50});
    panel.setSize({200, 100});
    REQUIRE((panel.contains({150, 60}, {1280, 720})), "inside the panel");
    REQUIRE((!panel.contains({50, 60}, {1280, 720}) && !panel.contains({150, 200}, {1280, 720})), "outside the panel");
    panel.hover(glm::vec2{50, 10});
    REQUIRE((panel.hovered() && panel.cursor() == glm::vec2{50, 10}), "local cursor while hovered");
    panel.hover(std::nullopt);
    REQUIRE((!panel.hovered()), "cursor left the panel");
}

TEST(Graphics_orbitControllerKeepsDistance, Lattice::Fixture) {
    Camera camera;
    camera.setPosition({0, 0, 5});
    ViewportArea viewport;
    viewport.place({1280, 720});
    OrbitCameraController controller;
    controller.attach(&camera, &viewport);
    controller.look = {100, 0};
    controller.update();
    REQUIRE((std::abs(glm::length(camera.transform().position) - 5.0f) < 1e-3f),
            "orbit keeps the distance to the pivot");
}

/// Closed and consistently oriented: welded by position, every edge is walked as often in
/// each direction (surface nets may share an edge among four faces); faces turn the way
/// their vertex normals point; normals are unit.
void checkClosed(const MeshData& mesh, const char* name) {
    std::map<std::tuple<long, long, long>, uint32_t> welded;
    std::vector<uint32_t> id(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const glm::vec3 p = mesh.vertices[i].position * 1e4f;
        id[i] = welded.try_emplace({std::lround(p.x), std::lround(p.y), std::lround(p.z)}, uint32_t(welded.size()))
                    .first->second;
        REQUIRE((std::abs(glm::length(mesh.vertices[i].normal) - 1.0f) < 1e-4f), name);
    }
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    for (size_t t = 0; t < mesh.indices.size(); t += 3) {
        const auto& a = mesh.vertices[mesh.indices[t]];
        const auto& b = mesh.vertices[mesh.indices[t + 1]];
        const auto& c = mesh.vertices[mesh.indices[t + 2]];
        REQUIRE((glm::dot(glm::cross(b.position - a.position, c.position - a.position),
                          a.normal + b.normal + c.normal) > 0),
                name);
        for (int k = 0; k < 3; ++k) ++edges[{id[mesh.indices[t + k]], id[mesh.indices[t + (k + 1) % 3]]}];
    }
    for (const auto& [edge, count] : edges)
        REQUIRE((edges.contains({edge.second, edge.first}) && edges.at({edge.second, edge.first}) == count), name);
}

TEST(Graphics_meshEdgesOfShapes, Lattice::Fixture) {
    const auto count = [](const std::vector<MeshEdge>& edges, auto predicate) {
        return std::ranges::count_if(edges, predicate);
    };
    const auto crease = [](const MeshEdge& e) { return e.cosine < 0.866f; };
    const auto box = meshEdges(MeshShapes::box({1.0f, 0.5f, 0.25f}));
    REQUIRE((box.size() == 18 && count(box, crease) == 12), "a box: 12 creases, 6 flat diagonals");
    const auto sphere = meshEdges(MeshShapes::sphere(1.0f, 32, 16));
    REQUIRE((count(sphere, crease) == 0), "a fine sphere has no creases");
}

TEST(Graphics_attributesResolveColumnsByName, Lattice::Fixture) {
    const std::vector<ColumnInfo> particles{{"x", ColumnType::F32, 0}, {"kind", ColumnType::U32, 1}};
    const std::vector<ColumnInfo> kinds{{"Color", ColumnType::Color, 0}, {"Radius", ColumnType::F32, 1}};
    const AttributeColumns columns{particles, kinds};
    REQUIRE((resolveAttribute("", columns, ColumnType::F32).source == Attribute::None), "none");
    const auto x = resolveAttribute("x", columns, ColumnType::F32);
    REQUIRE((x.source == Attribute::Element && x.column == 0), "a column of the elements");
    const auto radius = resolveAttribute("table.Radius", columns, ColumnType::F32);
    REQUIRE((radius.source == Attribute::Table && radius.column == 1), "a column of the table");
    std::string message;
    try {
        resolveAttribute("Radius", columns, ColumnType::F32);
    } catch (const Lattice::ExceptionBase& error) { message = error.what(); }
    REQUIRE((message.find("x, table.Radius") != std::string::npos), "a miss names the columns of its type");
    bool refused = false;
    try {
        resolveAttribute("kind", columns, ColumnType::F32);
    } catch (const Lattice::ExceptionBase&) { refused = true; }
    REQUIRE(refused, "a column of another type is refused");
}

TEST(Graphics_meshShapesAreClosed, Lattice::Fixture) {
    checkClosed(MeshShapes::box({1.0f, 0.5f, 0.25f}), "box is closed and outward");
    checkClosed(MeshShapes::sphere(1.0f, 24, 12), "sphere is closed and outward");
    const MeshData torus = MeshShapes::torus(1.0f, 0.3f, 32, 12);
    checkClosed(torus, "torus is closed and outward");
    REQUIRE((torus.triangles() == 2 * 32 * 12), "torus has 2 · segments · sides triangles");
}

/// A frame of 64×64 into a texture, read back as RGBA8.
std::vector<uint8_t> drawFrame(Wgpu::Device& device, Viewport& viewport) {
    constexpr uint32_t size = 64, row = Wgpu::CommandList::RowAlignment;
    Wgpu::Texture color{device,
                        {.width = size,
                         .height = size,
                         .format = Wgpu::TextureFormat::RGBA8Unorm,
                         .usage = Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource,
                         .label = "test/color"}};
    Wgpu::Texture depth{device,
                        {.width = size,
                         .height = size,
                         .format = viewport.scene().layout().depthFormat(),
                         .usage = Wgpu::TextureUsage::RenderAttachment,
                         .label = "test/depth"}};
    Wgpu::Buffer staging{device,
                         {.size = row * size,
                          .usage = Wgpu::BufferUsage::CopySource | Wgpu::BufferUsage::CopyDestination,
                          .label = "test/frame"}};
    Wgpu::CommandList commands{device};
    {
        RenderPass pass{commands, color, {0, 0, 0, 1}, &depth};
        viewport.render(pass, {size, size});
    }
    commands.copyTexture(color, staging, row);
    commands.submit();
    const auto bytes = device.readBuffer(staging, 0, staging.size());
    std::vector<uint8_t> pixels(size * size * 4);
    for (uint32_t y = 0; y < size; ++y) std::memcpy(pixels.data() + y * size * 4, bytes.data() + y * row, size * 4);
    return pixels;
}

/// A lit sphere in front of the camera covers the center and leaves the corners clear;
/// every combination of the display axes builds its pipelines without validation errors.
void meshIsDrawnAndLit(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        Scene scene{device, Wgpu::TextureFormat::RGBA8Unorm};
        auto& layout = scene.layout();
        BlinnPhong lighting;
        layout.setLighting(&lighting);
        Camera camera;
        camera.setPosition({0, 0, 3});
        Viewport viewport{scene};
        viewport.setCamera(&camera);
        GpuMesh mesh{device, MeshShapes::sphere(1.0f, 32, 16), "sphere"};
        ShadedMesh renderer{layout};
        Material material;
        MeshObject object{mesh};
        object.setMaterial(&material);
        object.setRenderer(&renderer);
        Light light{.direction = {0, 0, -1}};
        scene.setObjects({&object});
        scene.setLights({&light});

        auto pixels = drawFrame(device, viewport);
        const auto at = [&](uint32_t x, uint32_t y) { return pixels[(y * 64 + x) * 4]; };
        REQUIRE((at(32, 32) > 100), "the lit sphere covers the center");
        REQUIRE((at(1, 1) == 0), "corners stay clear");
        scene.setLights({});
        pixels = drawFrame(device, viewport);
        REQUIRE((at(32, 32) < 50), "without lights only the ambient light is left");

        object.style.triangles = true;
        material.opacity = 0.5f;
        object.style.cullBack = false;
        drawFrame(device, viewport);
        object.style.triangles = false;
        material.opacity = 1.0f;
        // Every combination of the axes builds its pipelines.
        for (const char* surface : {"shaded", "flat", "none"})
            for (const char* lines : {"visible", "hidden-dashed", "hidden-solid"})
                for (const bool xray : {false, true})
                    for (const bool triangles : {false, true}) {
                        object.style.surface = surface;
                        object.style.edges = true;
                        object.style.edgeMode = lines;
                        object.style.xray = xray;
                        object.style.triangles = triangles;
                        drawFrame(device, viewport);
                    }
        object.style.xray = false;
        object.style.triangles = false;
        object.style.edges = true;
        object.style.edgeMode = "visible";
        object.style.surface = "none";
        pixels = drawFrame(device, viewport);
        REQUIRE((at(32, 32) == 0 && at(32 + 31, 32) == 0), "no surface: no faces, no creases inside a sphere");
        REQUIRE((object.transparent()), "no surface blends over the scene");
        object.style.surface = "flat";
        pixels = drawFrame(device, viewport);
        REQUIRE((at(32, 32) > 200 && !object.transparent()), "a flat surface is filled and opaque");
        object.style.xray = true;
        pixels = drawFrame(device, viewport);
        REQUIRE((at(32, 32) > 0 && at(32, 32) < 200 && object.transparent()), "x-ray sees through the surface");
    }
    REQUIRE((device.resources().size() == 0), "mesh resources are released");
    REQUIRE((Wgpu::errorCount() == errors), "mesh pipelines in every mode match the layouts");
}

bool inkNear(std::span<const uint8_t> pixels, glm::vec2 ndc) {
    const int x = int((ndc.x * 0.5f + 0.5f) * 64), y = int((0.5f - ndc.y * 0.5f) * 64);
    for (int v = std::max(0, y - 2); v <= std::min(63, y + 2); ++v)
        for (int u = std::max(0, x - 2); u <= std::min(63, x + 2); ++u)
            if (pixels[(v * 64 + u) * 4] > 100) return true;
    return false;
}

void checkVisibleBoxEdges(std::span<const uint8_t> pixels, const MeshData& data, const MeshObject& object,
                          const Camera& camera) {
    for (const auto& edge : *data.edges) {
        const auto midpoint = 0.5f * (edge.first + edge.second);
        const auto world = glm::vec3(object.model() * glm::vec4(midpoint, 1));
        bool visible = false;
        for (int axis = 0; axis < 3; ++axis) {
            if (std::abs(std::abs(midpoint[axis]) - 0.6f) > 1e-5f) continue;
            glm::vec3 normal{0};
            normal[axis] = std::copysign(1.0f, midpoint[axis]);
            visible |= glm::dot(glm::mat3(object.model()) * normal, camera.transform().position - world) > 1e-3f;
        }
        const auto clip = camera.viewProjection(1) * glm::vec4(world, 1);
        if (visible)
            REQUIRE(inkNear(pixels, glm::vec2(clip) / clip.w), "every visible geometric edge survives rotation");
    }
}

size_t frameInk(std::span<const uint8_t> pixels) {
    size_t count = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) count += pixels[i] > 100;
    return count;
}

void checkFrameModes(Wgpu::Device& device, Viewport& viewport, MeshObject& object) {
    object.style.edgeMode = "visible";
    const auto visible = frameInk(drawFrame(device, viewport));
    object.style.edgeMode = "hidden-dashed";
    const auto dashed = frameInk(drawFrame(device, viewport));
    object.style.edgeMode = "hidden-solid";
    const auto solid = drawFrame(device, viewport);
    REQUIRE(visible > 0 && dashed > visible && frameInk(solid) > dashed,
            "the three frame modes add dashed hidden lines, then their complete solid curves");
    object.style.edges = false;
    REQUIRE(frameInk(drawFrame(device, viewport)) == 0, "the frame checkbox hides every class of geometric edge");
    object.style.edges = true;
    REQUIRE(drawFrame(device, viewport) == solid, "the checkbox preserves mode, color and width");
    object.style.edgeMode = "visible";
}

void geometricFrameIsDrawn(Wgpu::Device& device) {
    Scene scene{device, Wgpu::TextureFormat::RGBA8Unorm};
    BlinnPhong lighting;
    scene.layout().setLighting(&lighting);
    Camera camera;
    camera.setPosition({0, 0, 3});
    Viewport viewport{scene};
    viewport.setCamera(&camera);
    const Geometry::Space space{glm::vec3(-2), glm::vec3(4)};
    const auto data = *Brep::mesh(Geometry::Shape::box(glm::vec3(0.6f)).compile(), space, 0.001);
    GpuMesh mesh{device, data};
    ShadedMesh renderer{scene.layout()};
    MeshObject object{mesh};
    object.setRenderer(&renderer);
    object.style.surface = "none";
    object.style.edges = true;
    object.style.edgeMode = "visible";
    object.style.edgeColor = Lattice::Rgb::hex(0xffffff);
    object.style.cullBack = false;
    scene.setObjects({&object});
    for (int angle = 0; angle < 360; angle += 15) {
        object.setRotation(glm::quat(glm::radians(glm::vec3(23, angle, 11))));
        checkVisibleBoxEdges(drawFrame(device, viewport), data, object, camera);
    }
    checkFrameModes(device, viewport, object);
    object.setRotation({1, 0, 0, 0});
    mesh.upload(*Brep::mesh(Geometry::Shape::sphere(0.7f).compile(), space, 0.001));
    const auto pixels = drawFrame(device, viewport);
    for (size_t i = 0; i < pixels.size(); i += 4) REQUIRE(pixels[i] == 0, "a sphere draws no silhouette or seam");
    auto clipped = data;
    clipped.edges =
        std::vector<MeshEdge>{{.first = {0.2f, 0, 4}, .second = {-0.3f, 0, 1}, .end = 3.05f, .kind = MeshEdge::Sharp}};
    mesh.upload(clipped);
    const auto near = drawFrame(device, viewport);
    size_t ink = 0;
    for (size_t i = 0; i < near.size(); i += 4) ink += near[i] > 100;
    REQUIRE(ink > 20, "a segment crossing the near plane is clipped and remains visible");
}

std::string layoutShader() { return Wgpu::readShader(TEST_SHADERS "/layouts.wgsl"); }

void pipelinesShareTheCameraLayout(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        const std::array<Wgpu::LayoutEntry, 1> cameraEntries{{{.binding = 0, .type = Wgpu::BindingType::Uniform}}};
        const std::array<Wgpu::LayoutEntry, 1> dataEntries{
            {{.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex}}};
        Wgpu::BindingLayout cameraLayout{device, cameraEntries, "camera"};
        Wgpu::BindingLayout dataLayout{device, dataEntries, "data"};
        Wgpu::Shader shader{device, {.source = layoutShader(), .label = "layouts"}};
        // Two pipelines on the same camera layout: one bind group serves both.
        RenderPipeline flat{device, shader, {.layouts = {&cameraLayout, &dataLayout}, .label = "flat"}};
        RenderPipeline deep{device,
                            shader,
                            {.depthFormat = Wgpu::TextureFormat::Depth32Float,
                             .layouts = {&cameraLayout, &dataLayout},
                             .label = "deep"}};
    }
    REQUIRE((Wgpu::errorCount() == errors), "pipelines with and without depth on one camera layout");
    {
        const std::array<Wgpu::LayoutEntry, 1> cameraEntries{{{.binding = 0, .type = Wgpu::BindingType::Uniform}}};
        Wgpu::BindingLayout cameraLayout{device, cameraEntries, "camera"};
        Wgpu::Shader shader{device, {.source = layoutShader(), .label = "layouts"}};
        try {
            RenderPipeline missing{device, shader, {.layouts = {&cameraLayout}, .label = "missing group 1"}};
        } catch (const Lattice::ExceptionBase&) {}
    }
    REQUIRE((Wgpu::errorCount() > errors), "a pipeline without the data group is reported");
}

bool sceneResourcesOnDevice() {
    Wgpu::Instance instance;
    try {
        Wgpu::Device device{instance};
        const auto errors = Wgpu::errorCount();
        {
            Scene scene{device};
            Viewport viewport{scene};
            TestObject marker{scene.layout(), TEST_SHADERS "/circle.wgsl"};
            scene.setObjects({&marker});
            REQUIRE((scene.objects().size() == 1), "scene draws its objects");
            // scene (camera group, lights) + viewport (camera, group) + object (layout,
            // uniform, group, shader, pipeline)
            REQUIRE((device.resources().size() == 9), "scene owns its GPU resources");
        }
        REQUIRE((device.resources().size() == 0), "scene releases its resources");
        {
            RenderLayout layout{device, Wgpu::TextureFormat::BGRA8Unorm};
            const auto before = device.resources().size();
            ImpostorSpheres renderer{layout};
            ShadedMesh meshes{layout};
            REQUIRE((device.resources().size() == before), "a renderer builds no program until it draws");
        }
        REQUIRE((device.resources().size() == 0), "spheres release their resources");
        REQUIRE((Wgpu::errorCount() == errors), "object pipeline matches the shared camera layout");
        pipelinesShareTheCameraLayout(device);
        meshIsDrawnAndLit(device);
        return true;
    } catch (const Lattice::ExceptionBase& error) { SKIP(error.what()); }
}
}

TEST(Graphics_sceneResourcesOnDevice, Lattice::Fixture) { (void)sceneResourcesOnDevice(); }

TEST(Graphics_geometricFrameOnDevice, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> device;
    try {
        device = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    const auto errors = Wgpu::errorCount();
    geometricFrameIsDrawn(*device);
    REQUIRE(device->resources().size() == 0 && device->pendingCallbacks() == 0, "frame resources are released");
    REQUIRE(Wgpu::errorCount() == errors, "rotating, empty and near-clipped frames have no validation errors");
}

namespace {
constexpr auto Center = (32 * 64 + 32) * 4;

bool red(const std::vector<uint8_t>& pixels) { return pixels[Center] > pixels[Center + 1] + 20; }
bool green(const std::vector<uint8_t>& pixels) { return pixels[Center + 1] > pixels[Center] + 20; }
}

TEST(Graphics_spheresOfPublishedParticles, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        Domains domains{device};
        // The particles as a simulation publishes them: two fields of a part — positions (with a
        // column the spheres do not draw) and kinds — published at the end of its step.
        const auto f32 = Data::typeDesc<float>();
        Data::Table table{{.parts = 1, .capacity = 4}};
        const auto field = table.add("positions", {{"speed", f32}, {"x", f32}, {"y", f32}, {"z", f32}}, {.buffers = 4});
        const auto kindField = table.add("kinds", {{"kind", Data::typeDesc<uint32_t>()}}, {.buffers = 4});
        Particles particles;
        particles.add({0, 0, 0}, 1);
        // The kinds as AtomData has them: a 1-part Data::Table with color and radius.
        Data::Table kinds{{.parts = 1, .capacity = 4}};
        const auto kindsField = kinds.add("kinds", {{"Color", Data::typeDesc<Lattice::Rgba8>()}, {"Radius", f32}});
        kinds.setRows(0, 2);
        {
            auto write = kinds.field(kindsField, 0).write(domains.host);
            REQUIRE(bool(write));
            const auto view = Data::Cpu::columns(*write, kinds.schema(kindsField));
            view.setRows(2);
            view.column<Lattice::Rgba8>(0)[0] = Lattice::Rgba8{255, 0, 0, 255};
            view.column<Lattice::Rgba8>(0)[1] = Lattice::Rgba8{0, 255, 0, 255};
            view.column<float>(1)[0] = 0.8f;
            view.column<float>(1)[1] = 0.8f;
            kinds.field(kindsField, 0).publish(std::move(*write));
        }
        Data::Publication published{table, {field, kindField}};
        Transfer::Stamp lastKinds{};
        const auto publishTable = [&] {
            auto write = table.field(field, 0).write(domains.host);
            auto kindWrite = table.field(kindField, 0).write(domains.host);
            REQUIRE((write && kindWrite));
            const auto view = Data::Cpu::columns(*write, table.schema(field));
            const auto kindView = Data::Cpu::columns(*kindWrite, table.schema(kindField));
            view.setRows(particles.size());
            kindView.setRows(particles.size());
            for (size_t i = 0; i < particles.size(); ++i) {
                view.column<float>(1)[i] = particles.centers[i].x;
                view.column<float>(2)[i] = particles.centers[i].y;
                view.column<float>(3)[i] = particles.centers[i].z;
                kindView.column<uint32_t>(0)[i] = particles.kinds[i];
            }
            const auto stamp = table.field(field, 0).publish(std::move(*write)).stamp();
            lastKinds = table.field(kindField, 0).publish(std::move(*kindWrite)).stamp();
            published.publish();
            return stamp;
        };
        publishTable();
        {
            Data::FieldInput particlesIn{published, field, 0, domains.gpu};
            Data::FieldInput kindsOf{published, kindField, 0, domains.gpu};
            Data::FieldInput kindsIn{kinds, 0, 0, domains.gpu};
            domains.serveUntil([&] { return particlesIn.read() && kindsOf.read() && kindsIn.read(); });
            REQUIRE((particlesIn.read()->lease()->storage().domain() == Transfer::DomainId{2}),
                    "the particles are on the GPU");

            Scene scene{device, Wgpu::TextureFormat::RGBA8Unorm};
            auto& layout = scene.layout();
            BlinnPhong lighting;
            layout.setLighting(&lighting);
            Camera camera;
            camera.setPosition({0, 0, 3});
            Viewport viewport{scene};
            viewport.setCamera(&camera);
            Light light{.direction = {0, 0, -1}};
            scene.setLights({&light});
            Spheres spheres{{{&particlesIn, &kindsOf}}, &kindsIn};
            REQUIRE((!spheres.bind(Spheres::Value::Kind, "kind") &&
                     !spheres.bind(Spheres::Value::Color, "table.Color") &&
                     !spheres.bind(Spheres::Value::Radius, "table.Radius")),
                    "kind, color and radius bound by name");
            REQUIRE((spheres.bind(Spheres::Value::Color, "table.Radius").has_value() && spheres.color == "table.Color"),
                    "a column of another type is refused, the binding stays");
            spheres.radiusScale() = 1.0f;
            scene.setObjects({&spheres});
            drawFrame(device, viewport);
            REQUIRE((spheres.count() == 0), "no renderer, nothing drawn");

            ImpostorSpheres renderer{layout};
            spheres.setRenderer(&renderer);
            auto pixels = drawFrame(device, viewport);
            REQUIRE((spheres.count() > 0 && green(pixels)), "kind 1 picks the second row of the table");

            // The material tints every sphere: green × red is dark, a red material on white is red.
            Material redMaterial{.color = {1, 0, 0}, .params = {0.0f, 32.0f, 0.0f, 0.0f}}; // no highlight
            spheres.setMaterial(&redMaterial);
            pixels = drawFrame(device, viewport);
            REQUIRE((pixels[Center] < 20 && pixels[Center + 1] < 20), "the color of the kind × the material");
            REQUIRE((!spheres.bind(Spheres::Value::Color, "")), "no color attribute");
            REQUIRE(red(drawFrame(device, viewport)), "the material alone");
            spheres.setMaterial(nullptr);
            REQUIRE((!spheres.bind(Spheres::Value::Color, "table.Color")), "color by kind again");

            // Another lighting model: the program is rebuilt, the object and its inputs stay.
            BlinnPhong other;
            layout.setLighting(&other);
            REQUIRE(green(drawFrame(device, viewport)), "a new lighting model draws the same spheres");
            layout.setLighting(nullptr);
            drawFrame(device, viewport);
            REQUIRE((spheres.count() == 0), "without a lighting model nothing is lit or drawn");
            layout.setLighting(&lighting);

            // Five particles in a grown table: its columns move, the input follows them.
            const auto before = particlesIn.read()->capacity();
            particles.add({5, 5, 0}, 0);
            particles.add({-5, 5, 0}, 0);
            particles.add({5, -5, 0}, 0);
            particles.add({-5, -5, 0}, 0);
            particles.kinds[0] = 0;
            Data::Cpu::grow(table, 2 * before, domains.host);
            const auto five = publishTable();
            domains.serveUntil([&] {
                return particlesIn.read()->lease()->stamp() == five && kindsOf.read()->lease()->stamp() == lastKinds;
            });
            REQUIRE((!particlesIn.error()), "the input follows a new layout");
            pixels = drawFrame(device, viewport);
            REQUIRE((spheres.count() == 2 * before && red(pixels)),
                    "the capacity is drawn, rows past five skipped; kind 0 is red");

            // An encoded but unsubmitted draw holds the versions it uses.
            Wgpu::Texture target{device,
                                 {.width = 64,
                                  .height = 64,
                                  .format = Wgpu::TextureFormat::RGBA8Unorm,
                                  .usage = Wgpu::TextureUsage::RenderAttachment}};
            Wgpu::Texture depth{device,
                                {.width = 64,
                                 .height = 64,
                                 .format = layout.depthFormat(),
                                 .usage = Wgpu::TextureUsage::RenderAttachment}};
            Wgpu::CommandList frame{device};
            {
                RenderPass pass{frame, target, {0, 0, 0, 1}, &depth};
                viewport.render(pass, {64, 64});
            }
            particlesIn.close();
            kindsOf.close();
            kindsIn.close();
            domains.serve();
            REQUIRE((!particlesIn.idle()), "retirement waits for an encoded draw");
            frame.submit();
            domains.serveUntil([&] { return particlesIn.idle() && kindsOf.idle() && kindsIn.idle(); });
        }
        published.close();
        domains.serveUntil([&] { return published.idle(); });
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0), "spheres release their resources");
    REQUIRE((Wgpu::errorCount() == errors), "sphere draws have no validation errors");
}

TEST(Graphics_spheresOwnInputsFromPublishedSource, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        Domains domains{device};
        const auto f32 = Data::typeDesc<float>();
        Data::Table table{{.parts = 1, .capacity = 4}};
        const auto posField = table.add("positions", {{"x", f32}, {"y", f32}, {"z", f32}}, {.buffers = 4});
        const auto kindField = table.add("kinds", {{"kind", Data::typeDesc<uint32_t>()}}, {.buffers = 4});
        Data::Table lookup{{.parts = 1, .capacity = 4}};
        const auto lookupField = lookup.add("kinds", {{"Color", Data::typeDesc<Lattice::Rgba8>()}, {"Radius", f32}});
        {
            auto w = lookup.field(lookupField, 0).write(domains.host);
            const auto v = Data::Cpu::columns(*w, lookup.schema(lookupField));
            v.setRows(1);
            v.column<Lattice::Rgba8>(0)[0] = Lattice::Rgba8{0, 255, 0, 255};
            v.column<float>(1)[0] = 0.8f;
            lookup.field(lookupField, 0).publish(std::move(*w));
        }
        Data::Publication published{table, {posField, kindField}, &lookup};
        {
            auto wp = table.field(posField, 0).write(domains.host);
            auto wk = table.field(kindField, 0).write(domains.host);
            const auto vp = Data::Cpu::columns(*wp, table.schema(posField));
            const auto vk = Data::Cpu::columns(*wk, table.schema(kindField));
            vp.setRows(1);
            vk.setRows(1);
            vp.column<float>(0)[0] = vp.column<float>(1)[0] = vp.column<float>(2)[0] = 0.0f;
            vk.column<uint32_t>(0)[0] = 0;
            table.field(posField, 0).publish(std::move(*wp));
            table.field(kindField, 0).publish(std::move(*wk));
            published.publish();
        }
        {
            Scene scene{device, Wgpu::TextureFormat::RGBA8Unorm};
            BlinnPhong lighting;
            scene.layout().setLighting(&lighting);
            Camera camera;
            camera.setPosition({0, 0, 3});
            Viewport viewport{scene};
            viewport.setCamera(&camera);
            Light light{.direction = {0, 0, -1}};
            scene.setLights({&light});

            Spheres spheres{published, domains.gpu};
            REQUIRE((!spheres.bind(Spheres::Value::Kind, "kind") &&
                     !spheres.bind(Spheres::Value::Color, "table.Color") &&
                     !spheres.bind(Spheres::Value::Radius, "table.Radius")));
            spheres.radiusScale() = 1.0f;
            ImpostorSpheres renderer{scene.layout()};
            spheres.setRenderer(&renderer);
            scene.setObjects({&spheres});

            std::vector<uint8_t> pixels;
            domains.serveUntil([&] {
                pixels = drawFrame(device, viewport);
                return spheres.count() > 0;
            });
            REQUIRE(green(pixels), "Spheres(PublishedSource, DomainAPI) draws directly without external FieldInputs");
            spheres.close();
            domains.serveUntil([&] { return spheres.idle(); });
        }
        published.close();
        lookup.close();
        domains.serveUntil([&] { return published.idle() && lookup.idle(); });
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0));
    REQUIRE((Wgpu::errorCount() == errors));
}

TEST(Graphics_gpuSourceIsAliasedWithoutACopy, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        Domains domains{device};
        Transfer::Source source{{9, 4}};
        const std::array<glm::vec4, 1> red{{{1, 0, 0, 0.8f}}};
        auto write = domains.gpu.provider().allocate({sizeof(red), alignof(glm::vec4), 1});
        device.writeBuffer(Transfer::Wgpu::buffer(write), 0, std::as_bytes(std::span(red)));
        auto done = std::make_shared<Async::CompletionSource>();
        device.submitWrites();
        device.onSubmittedWorkDone([done](std::exception_ptr error) {
            if (error)
                done->fail(error);
            else
                done->succeed();
        });
        source.publish(std::move(write), Transfer::Changes::full(), done->completion());
        Transfer::Input input{source, domains.gpu};
        domains.serveUntil([&] { return bool(input.latest()); });
        REQUIRE((input.stats().copiedBytes == 0 && &input.latest()->storage() == &source.latest()->storage()),
                "a source in the same domain is read in place");
        input.close();
        domains.serveUntil([&] { return input.idle(); });
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0));
    REQUIRE((Wgpu::errorCount() == errors));
}

TEST(Graphics_wallsOfPublishedBoundaries, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        struct TestShapeSource final : Geometry::ShapeSourceAPI {
            std::shared_ptr<const Geometry::ShapeSnapshot> current;
            uint64_t nextVersion = 1;
            void set(const Geometry::Space& space, const Geometry::Shape& shape) {
                current = std::make_shared<Geometry::ShapeSnapshot>(
                    Geometry::ShapeSnapshot{space, shape.compile(), nextVersion++});
            }
            std::shared_ptr<const Geometry::ShapeSnapshot> shapeSnapshot() const noexcept override { return current; }
        };
        TestShapeSource source;
        const Geometry::Space space{glm::vec3(-1.0f), glm::vec3(2.0f)};
        GpuMesh mesh{device};
        BoundaryMesher mesher{&source, mesh, 32};
        REQUIRE((!mesher.update() && mesh.indexCount() == 0), "nothing published, no surface");
        source.set(space, Geometry::Shape::sphere(0.61f));
        REQUIRE((mesher.update() && mesh.indexCount() > 0), "published boundaries build the net");
        const auto sphere = mesh.indexCount();
        REQUIRE((!mesher.update()), "the same version is not rebuilt");
        source.set(space, Geometry::Shape::sphere(0.83f));
        REQUIRE((mesher.update() && mesh.indexCount() != sphere), "a new shape rebuilds the surface");
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0));
    REQUIRE((Wgpu::errorCount() == errors), "the walls of published boundaries are valid");
}

TEST(Graphics_implicitBoundaryOnDevice, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        using Geometry::Shape;
        const Shape shape = Shape::smoothUnion(Shape::sphere(0.6f).translated({-0.4f, 0, 0}),
                                               Shape::sphere(0.6f).translated({0.4f, 0, 0}), 0.3f);
        const Geometry::Field field{shape};
        GpuMesh mesh{device};
        BoundaryMesher generator{nullptr, mesh, 48};
        generator.set(Geometry::Space{glm::vec3(-1.2f), glm::vec3(2.4f)}, shape.compile());
        REQUIRE(generator.update() && mesh.indexCount() > 0 && mesh.edgeCount() > 0,
                "the implicit surface and its analytic blend boundaries are built");
        std::vector<uint32_t> indices(mesh.indexCount());
        device.readBuffer(*mesh.indices(), 0, std::as_writable_bytes(std::span(indices)));
        std::vector<MeshVertex> vertices(*std::ranges::max_element(indices) + 1);
        device.readBuffer(*mesh.vertices(), 0, std::as_writable_bytes(std::span(vertices)));
        for (const auto& v : vertices)
            REQUIRE(std::abs(field.distance(v.position)) < 0.15f * 2.4f / 48,
                    "numerical vertices follow the original smooth formula");
        REQUIRE(!generator.update(), "an unchanged expression does not rebuild");
        generator.set(Geometry::Space{glm::vec3(-1.2f), glm::vec3(2.4f)}, Shape::sphere(0.6f).compile());
        REQUIRE(generator.update() && mesh.edgeCount() == 0, "switching back to an analytic sphere removes old curves");
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0,
            "both geometry paths release their resources");
    REQUIRE(Wgpu::errorCount() == errors, "the numerical surface and frame have no validation errors");
}

TEST(Graphics_captureFrameRendersBackgroundAndObject, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        // Default Scene uses BGRA8Unorm: captureFrame must swizzle BGRA->RGBA and unpack 256B rows.
        Scene scene{device};
        scene.background = Lattice::Rgb{0.25f, 0.50f, 0.75f};
        Camera camera;
        camera.setPosition({0.0f, 0.0f, 3.0f});

        bool invalidThrew = false;
        try {
            (void)captureFrame(scene, camera, 0, 32);
        } catch (const std::invalid_argument&) { invalidThrew = true; }
        REQUIRE(invalidThrew, "zero capture dimensions are rejected");

        const CapturedFrame frame = captureFrame(scene, camera, 64, 32);
        REQUIRE(frame.width == 64 && frame.height == 32 && frame.rgba.size() == 64u * 32u * 4u,
                "captured frame has expected tightly packed RGBA8 dimensions");

        const auto nearByte = [](uint8_t value, uint8_t target) { return std::abs(int(value) - int(target)) <= 2; };
        for (size_t pixel : {size_t{0}, size_t{63}, size_t{31 * 64}, size_t{31 * 64 + 63}}) {
            const size_t offset = pixel * 4;
            REQUIRE(nearByte(frame.rgba[offset + 0], 64) && nearByte(frame.rgba[offset + 1], 128) &&
                        nearByte(frame.rgba[offset + 2], 191) && nearByte(frame.rgba[offset + 3], 255),
                    "captured RGBA matches background color across corners");
        }
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0,
            "captureFrame releases temporary GPU resources cleanly");
    REQUIRE(Wgpu::errorCount() == errors, "captureFrame produces no WebGPU validation errors");
}

TEST(Graphics_frameCapturerReusesOffscreenAndTapsViewport, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;
    const auto errors = Wgpu::errorCount();
    {
        Scene scene{device};
        scene.background = Lattice::Rgb{0.25f, 0.50f, 0.75f};
        Camera camera;
        camera.setPosition({0.0f, 0.0f, 3.0f});

        // Standalone offscreen reuse across multiple frames + buffer recycling.
        FrameCapturer capturer{scene};
        REQUIRE(capturer.pixelFormat() == PixelFormat::BGRA8, "default scene uses BGRA8");
        std::vector<RawFrame> collected;
        for (int i = 0; i < 3; ++i) {
            while (!capturer.submit(scene, camera, 48, 24)) {
                if (auto ready = capturer.poll()) collected.push_back(std::move(*ready));
                device.wait();
                device.serve();
            }
        }
        for (auto& remaining : capturer.drain()) collected.push_back(std::move(remaining));
        REQUIRE(collected.size() == 3, "all three offscreen frames returned in FIFO order");
        REQUIRE(capturer.idle(), "capturer is idle after drain");
        for (auto& raw : collected) {
            REQUIRE(raw.width == 48 && raw.height == 24 && raw.pixels.size() == 48u * 24u * 4u);
            REQUIRE(std::abs(int(raw.pixels[0]) - 191) <= 2 && std::abs(int(raw.pixels[1]) - 128) <= 2 &&
                        std::abs(int(raw.pixels[2]) - 64) <= 2 && raw.pixels[3] == 255,
                    "BGRA8 pixels match background without CPU swizzle");
            capturer.recycle(std::move(raw.pixels));
        }

        // Shared single-render tap via ViewportCapture inside Render::frame().
        Render render{device, std::make_unique<TextureTarget>(device, scene.layout().colorFormat())};
        auto& target = static_cast<TextureTarget&>(render.target());
        target.resize({32, 16});
        Viewport viewport{scene};
        viewport.setCamera(&camera);
        render.setViewports({&viewport});

        auto tap = std::make_shared<ViewportCapture>();
        tap->size = glm::uvec2{32, 16};
        bool copied = false;
        tap->onFrame = [&](Wgpu::CommandList& commands, Wgpu::Texture& texture) {
            copied = capturer.copyFrom(commands, texture);
        };
        tap->onSubmitted = [&] {
            if (copied) capturer.beginReadback();
        };
        viewport.setCapture(tap);

        render.frame(0.0f);
        REQUIRE(copied, "ViewportCapture tapped rendered TextureTarget before submit");
        const auto tapped = capturer.drain();
        REQUIRE(tapped.size() == 1 && tapped[0].width == 32 && tapped[0].height == 16);
        REQUIRE(std::abs(int(tapped[0].pixels[0]) - 191) <= 2 && std::abs(int(tapped[0].pixels[2]) - 64) <= 2);
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0,
            "FrameCapturer releases all GPU staging and target resources cleanly");
    REQUIRE(Wgpu::errorCount() == errors, "FrameCapturer produces no WebGPU validation errors");
}
