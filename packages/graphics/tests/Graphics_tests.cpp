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
#include <boundaries/Shape.hpp>
#include <graphics/objects/Camera.hpp>
#include <graphics/GpuMesh.hpp>
#include <graphics/objects/MeshObject.hpp>
#include <graphics/MeshShapes.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/SdfMesher.hpp>
#include <graphics/DualContour.hpp>
#include <boundariescpu/Geometry.hpp>
#include <graphics/LightingModel.hpp>
#include <graphics/RenderLayout.hpp>
#include <graphics/Attribute.hpp>
#include <data/FieldInput.hpp>
#include <data/Publication.hpp>
#include <data/Rows.hpp>
#include <data/Table.hpp>
#include <graphics/RenderPipeline.hpp>
#include <graphics/objects/Spheres.hpp>
#include <graphics/renderers/ImpostorSpheres.hpp>
#include <graphics/renderers/ShadedMesh.hpp>
#include <tasks/Queue.hpp>
#include <transfer/Input.hpp>
#include <transfercpu/Domain.hpp>
#include <transfercpu/Storage.hpp>
#include <transfertasks/Executor.hpp>
#include <transferwgpu/Domain.hpp>
#include <transferwgpu/Storage.hpp>
#include <wgpu/ShaderFile.hpp>
#include "TestObject.hpp"
#include <graphics/Scene.hpp>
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
    const auto crease = [](const MeshEdge& e) {
        return e.second.w > 0 && glm::dot(glm::vec3(e.first), glm::vec3(e.second)) < 0.866f;
    };
    const auto boundary = [](const MeshEdge& e) { return e.second.w == 0; };
    const auto box = meshEdges(MeshShapes::box({1.0f, 0.5f, 0.25f}));
    REQUIRE((box.size() == 18 && count(box, crease) == 12 && count(box, boundary) == 0),
            "a box: 12 creases, 6 flat diagonals");
    const auto sphere = meshEdges(MeshShapes::sphere(1.0f, 32, 16));
    REQUIRE((count(sphere, crease) == 0 && count(sphere, boundary) == 0), "a fine sphere has no creases");
}

TEST(Graphics_attributesResolveColumnsByName, Lattice::Fixture) {
    const std::vector<ColumnInfo> particles{{"x", Data::ColumnType::F32, 0}, {"kind", Data::ColumnType::U32, 1}};
    const std::vector<ColumnInfo> kinds{{"Color", Data::ColumnType::Color, 0}, {"Radius", Data::ColumnType::F32, 1}};
    const AttributeColumns columns{particles, kinds};
    REQUIRE((resolveAttribute("", columns, Data::ColumnType::F32).source == Attribute::None), "none");
    const auto x = resolveAttribute("x", columns, Data::ColumnType::F32);
    REQUIRE((x.source == Attribute::Element && x.column == 0), "a column of the elements");
    const auto radius = resolveAttribute("table.Radius", columns, Data::ColumnType::F32);
    REQUIRE((radius.source == Attribute::Table && radius.column == 1), "a column of the table");
    std::string message;
    try {
        resolveAttribute("Radius", columns, Data::ColumnType::F32);
    } catch (const Lattice::ExceptionBase& error) { message = error.what(); }
    REQUIRE((message.find("x, table.Radius") != std::string::npos), "a miss names the columns of its type");
    bool refused = false;
    try {
        resolveAttribute("kind", columns, Data::ColumnType::F32);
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

TEST(Graphics_dualContourOfSphereAndPlane, Lattice::Fixture) {
    const SurfaceGrid grid{.origin = glm::vec3(-1.0f), .cellSize = glm::vec3(0.0625f), .cells = glm::uvec3(32)};
    const auto sphere = [](glm::vec3 p) { return 0.7f - glm::length(p - glm::vec3(0.05f, -0.02f, 0.03f)); };
    const MeshData mesh = dualContour(grid, sampleGrid(grid, sphere), sphere);
    REQUIRE((!mesh.indices.empty()), "the sphere has a surface");
    checkClosed(mesh, "the sphere net is closed and faces the region");
    float worst = 0.0f;
    for (const MeshVertex& vertex : mesh.vertices) {
        worst = std::max(worst, std::abs(sphere(vertex.position)));
        REQUIRE((glm::dot(vertex.normal, glm::vec3(0.05f, -0.02f, 0.03f) - vertex.position) > 0.0f),
                "normals point inward");
    }
    REQUIRE((worst < 0.05f * 0.0625f), "sphere vertices lie on the surface");

    const auto flat = [](glm::vec3 p) { return p.y - 0.3f; };
    const MeshData plane = dualContour(grid, sampleGrid(grid, flat), flat);
    REQUIRE((plane.triangles() == 2 * 31 * 31), "a plane through the grid: a quad per inner crossed edge");
    for (const MeshVertex& vertex : plane.vertices)
        REQUIRE((std::abs(vertex.position.y - 0.3f) < 1e-5f && vertex.normal.y > 0.999f),
                "plane net is flat and faces +y");
}

// A cube turned off the grid: surface nets rounded its edges and corners into a saw; the QEF vertex lies on the
// surface everywhere, on the edges and corners too, and the flat faces stay flat.
TEST(Graphics_dualContourKeepsSharpEdges, Lattice::Fixture) {
    const Boundaries::Shape cube = std::move(Boundaries::Shape::box(glm::vec3(0.6f)))
                                       .rotated(glm::quat(glm::radians(glm::vec3(25.0f, 35.0f, 10.0f))));
    const Boundaries::Cpu::Geometry geometry{cube};
    const auto distance = [&](glm::vec3 p) { return geometry.distance(p); };
    const SurfaceGrid grid{.origin = glm::vec3(-1.13f), .cellSize = glm::vec3(0.0625f), .cells = glm::uvec3(36)};
    const MeshData mesh = dualContour(grid, sampleGrid(grid, distance), distance);
    float worst = 0.0f;
    for (const MeshVertex& vertex : mesh.vertices) worst = std::max(worst, std::abs(distance(vertex.position)));
    REQUIRE((worst < 0.15f * 0.0625f), "every vertex is on the surface, edges and corners included");
    // Closed: every edge has its twin. A cell cutting both faces of an edge that passes outside it may fold a
    // triangle or two (one vertex for two pieces of surface): rare, not none.
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    size_t folded = 0;
    for (size_t t = 0; t < mesh.indices.size(); t += 3) {
        const auto& a = mesh.vertices[mesh.indices[t]];
        const auto& b = mesh.vertices[mesh.indices[t + 1]];
        const auto& c = mesh.vertices[mesh.indices[t + 2]];
        folded +=
            glm::dot(glm::cross(b.position - a.position, c.position - a.position), a.normal + b.normal + c.normal) <= 0;
        for (int k = 0; k < 3; ++k) ++edges[{mesh.indices[t + k], mesh.indices[t + (k + 1) % 3]}];
    }
    for (const auto& [edge, count] : edges) REQUIRE((edges.contains({edge.second, edge.first})), "the cube is closed");
    REQUIRE((folded * 1000 <= mesh.indices.size() / 3), "at most one triangle in a thousand folds");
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
            for (const char* lines : {"none", "visible", "hidden", "all"})
                for (const bool xray : {false, true})
                    for (const bool triangles : {false, true}) {
                        object.style.surface = surface;
                        object.style.edges = lines;
                        object.style.tangentEdges = lines;
                        object.style.xray = xray;
                        object.style.triangles = triangles;
                        drawFrame(device, viewport);
                    }
        object.style.xray = false;
        object.style.triangles = false;
        object.style.edges = "visible";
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

MeshData readMesh(Wgpu::Device& device, const SdfMesher& mesher) {
    MeshData data;
    data.vertices.resize(mesher.vertexCount());
    data.indices.resize(mesher.mesh().indexCount());
    device.readBuffer(*mesher.mesh().vertices(), 0, std::as_writable_bytes(std::span(data.vertices)));
    device.readBuffer(*mesher.mesh().indices(), 0, std::as_writable_bytes(std::span(data.indices)));
    return data;
}

/// The GPU net in bricks against the CPU net of the same grid. Sizes stay off the grid
/// planes: a surface through corners leaves their sign to rounding, which differs.
void sdfMeshMatchesTheCpu(Wgpu::Device& device) {
    using Boundaries::Shape;
    const auto errors = Wgpu::errorCount();
    {
        const Shape shape = Shape::cylinder(0.53f, 0.57f).rounded(0.17f) - Shape::sphere(0.31f);
        const Boundaries::Space space{glm::vec3(-1.0f), glm::vec3(2.0f)};
        GpuMesh mesh{device};
        SdfMesher mesher{device, nullptr, mesh, 48};
        REQUIRE((mesh.indexCount() == 0), "no boundaries, no surface");
        mesher.set(space, shape.compile());
        REQUIRE((mesher.update()), "arrived boundaries build the net");
        const Boundaries::Cpu::Geometry cpu{shape};
        const SurfaceGrid grid = mesher.grid();
        REQUIRE((grid.cells == glm::uvec3(48)), "the grid covers the space in whole bricks");
        const auto distance = [&](glm::vec3 p) { return cpu.distance(p); };
        const MeshData expected = dualContour(grid, sampleGrid(grid, distance), distance);
        const MeshData actual = readMesh(device, mesher);
        checkClosed(actual, "the GPU net is closed and faces the region");

        const auto cellOf = [&](glm::vec3 p) {
            const glm::uvec3 c = glm::uvec3((p - grid.origin) / grid.cellSize);
            return (size_t(c.z) * grid.cells.y + c.y) * grid.cells.x + c.x;
        };
        std::map<size_t, glm::vec3> cpuVertices;
        for (const MeshVertex& vertex : expected.vertices) cpuVertices[cellOf(vertex.position)] = vertex.position;
        size_t matched = 0;
        for (const MeshVertex& vertex : actual.vertices) {
            const auto found = cpuVertices.find(cellOf(vertex.position));
            if (found != cpuVertices.end() && glm::length(found->second - vertex.position) < 1e-3f * grid.cellSize.x)
                ++matched;
        }
        REQUIRE((matched * 1000 >= expected.vertices.size() * 998 &&
                 actual.vertices.size() * 1000 <= expected.vertices.size() * 1002),
                "GPU vertices are the CPU ones");
        REQUIRE((actual.indices.size() * 1000 >= expected.indices.size() * 995 &&
                 actual.indices.size() * 1000 <= expected.indices.size() * 1005),
                "GPU faces are the CPU ones");
        REQUIRE((mesher.activeBricks() < 6 * 6 * 6), "empty bricks are skipped");

        std::vector<MeshEdge> all(mesh.edgeCount());
        device.readBuffer(*mesh.edges(), 0, std::as_writable_bytes(std::span(all)));
        std::vector<MeshEdge> edges, tangents;
        for (const MeshEdge& e : all) (e.kind == MeshEdge::Face ? tangents : edges).push_back(e);
        REQUIRE((std::ranges::none_of(edges, [](const MeshEdge& e) { return e.second.w == 0; })),
                "a closed net has no boundary");
        // Two closed quad surfaces (the cylinder and the sphere): E = 2V − 8.
        const auto expectedEdges = 2 * int64_t(actual.vertices.size()) - 8;
        REQUIRE((std::abs(int64_t(edges.size()) - expectedEdges) * 200 <= expectedEdges),
                "one edge between neighbouring cells");

        // Tangent edges: where the rounding meets the side (|y| = 0.57 − 0.17 = 0.4) and the caps (r = 0.36), the
        // seams of the cylinder and the sphere (x = 0), and where the sphere's hole cuts the caps (a crease).
        size_t onRounding = 0;
        for (const MeshEdge& e : tangents)
            for (const glm::vec3 p : {glm::vec3(e.first), glm::vec3(e.second)}) {
                const float radial = glm::length(glm::vec2(p.x, p.z));
                if (std::abs(std::abs(p.y) - 0.4f) < 0.2f * grid.cellSize.x ||
                    std::abs(radial - 0.36f) < 0.2f * grid.cellSize.x || std::abs(p.x) < 0.2f * grid.cellSize.x)
                    ++onRounding;
            }
        REQUIRE((tangents.size() > 100 && onRounding * 10 >= tangents.size() * 2 * 9),
                "tangent edges lie where the rounding meets the faces and on the seams: " + std::to_string(onRounding) +
                    " of " + std::to_string(2 * tangents.size()) + " ends");

        REQUIRE((!mesher.update()), "nothing changed, nothing rebuilt");
        mesher.set(space, (Shape::cylinder(0.37f, 0.57f).rounded(0.17f) - Shape::sphere(0.21f)).compile());
        const uint32_t before = mesh.indexCount();
        REQUIRE((mesher.update() && mesh.indexCount() < before), "new parameters rebuild the net");
        mesher.resolution = 96;
        REQUIRE((mesher.update() && mesh.indexCount() > 2 * before), "a finer grid rebuilds the net");
    }
    REQUIRE((device.resources().size() == 0), "the generator and its mesh release their resources");
    REQUIRE((Wgpu::errorCount() == errors), "surface nets passes are valid");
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
        sdfMeshMatchesTheCpu(device);
        return true;
    } catch (const Lattice::ExceptionBase& error) { SKIP(error.what()); }
}
}

TEST(Graphics_sceneResourcesOnDevice, Lattice::Fixture) { (void)sceneResourcesOnDevice(); }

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
        const auto f32 = Lattice::tableType<float>();
        Data::Table table{{.parts = 1, .capacity = 4}};
        const auto field = table.add("positions", {{"speed", f32}, {"x", f32}, {"y", f32}, {"z", f32}}, {.buffers = 4});
        const auto kindField = table.add("kinds", {{"kind", Lattice::tableType<uint32_t>()}}, {.buffers = 4});
        Particles particles;
        particles.add({0, 0, 0}, 1);
        // The kinds as AtomData has them: a table of rows, color and radius.
        Data::Rows kinds{domains.host};
        kinds.add("kinds", {{"Color", Lattice::tableType<Data::Color>()}, {"Radius", f32}});
        static_cast<Lattice::Table&>(kinds).addRow(Data::Color{255, 0, 0, 255}, 0.8f);
        static_cast<Lattice::Table&>(kinds).addRow(Data::Color{0, 255, 0, 255}, 0.8f);
        Data::Publication published{table, {field, kindField}, domains.host};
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
            Data::FieldInput kindsIn{kinds.table(), 0, 0, domains.gpu};
            domains.serveUntil([&] { return particlesIn.latest() && kindsOf.latest() && kindsIn.latest(); });
            REQUIRE((particlesIn.latest()->lease()->storage().domain() == Transfer::DomainId{2}),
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
            const auto before = particlesIn.latest()->capacity();
            particles.add({5, 5, 0}, 0);
            particles.add({-5, 5, 0}, 0);
            particles.add({5, -5, 0}, 0);
            particles.add({-5, -5, 0}, 0);
            particles.kinds[0] = 0;
            table.reserve(2 * before, domains.host);
            const auto five = publishTable();
            domains.serveUntil([&] {
                return particlesIn.latest()->lease()->stamp() == five &&
                       kindsOf.latest()->lease()->stamp() == lastKinds;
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
        Domains domains{device};
        Transfer::Cpu::Provider owner{{1}};
        Transfer::Source source{{9, 5}};
        const Boundaries::Space space{glm::vec3(-1.0f), glm::vec3(2.0f)};
        const auto publishShape = [&](const Boundaries::Shape& shape) {
            const auto program = shape.compile();
            auto write = owner.allocate({.bytes = Boundaries::Published::bytes(program),
                                         .alignment = 16,
                                         .schema = Boundaries::Published::Schema});
            Boundaries::Published::encode(Transfer::Cpu::map(write), space, program);
            source.publish(std::move(write));
        };
        Transfer::Input boundaries{source, domains.host};
        {
            GpuMesh mesh{device};
            SdfMesher mesher{device, &boundaries, mesh, 32};
            REQUIRE((!mesher.update() && mesh.indexCount() == 0), "nothing published, no surface");
            publishShape(Boundaries::Shape::sphere(0.61f));
            domains.serveUntil([&] { return bool(boundaries.latest()); });
            REQUIRE((mesher.update() && mesh.indexCount() > 0), "published boundaries build the net");
            const auto sphere = mesh.indexCount();
            REQUIRE((!mesher.update()), "the same version is not rebuilt");
            publishShape(Boundaries::Shape::sphere(0.83f));
            bool rebuilt = false;
            domains.serveUntil([&] { return rebuilt = rebuilt || mesher.update(); });
            REQUIRE((mesh.indexCount() > sphere), "a new shape rebuilds the net");
        }
        boundaries.close();
        domains.serveUntil([&] { return boundaries.idle(); });
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0));
    REQUIRE((Wgpu::errorCount() == errors), "the walls of published boundaries are valid");
}
