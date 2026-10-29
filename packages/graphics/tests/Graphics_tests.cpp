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
#include <graphics/SdfMesh.hpp>
#include <graphics/SurfaceNets.hpp>
#include <boundariescpu/Geometry.hpp>
#include <graphics/LightingModel.hpp>
#include <graphics/RenderLayout.hpp>
#include <graphics/Attribute.hpp>
#include <data/Columns.hpp>
#include <data/SoA.hpp>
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
#include <graphics/Viewport.hpp>
#include <graphics/TransformMode.hpp>
#include <Lattice/tools/Exception.hpp>

namespace {

/// Publishes `values` as one host block into `source`.
template<class T>
Transfer::Stamp publish(Transfer::Source& source, Transfer::StorageProviderAPI& host, std::span<const T> values) {
    auto write = host.allocate({.bytes = values.size_bytes(), .alignment = 16, .schema = 1});
    if (!values.empty()) std::memcpy(Transfer::Cpu::map(write).data(), values.data(), values.size_bytes());
    return source.publish(std::move(write)).stamp();
}

/// All 32-bit columns of `table` published as a block, as ParticleSourceAPI publishes them.
Transfer::Stamp publishBlock(Transfer::Source& source, Transfer::StorageProviderAPI& host, const Data::SoA& table) {
    const Data::ColumnsBlock block{table};
    auto write = host.allocate({.bytes = block.bytes(), .alignment = 16, .schema = block.schemaKey()});
    block.write(Transfer::Cpu::map(write));
    return source.publish(std::move(write)).stamp();
}

// clang-format off
struct PSpeed { using type = float; static constexpr std::string_view name = "speed"; };
struct PX { using type = float; static constexpr std::string_view name = "x"; };
struct PY { using type = float; static constexpr std::string_view name = "y"; };
struct PZ { using type = float; static constexpr std::string_view name = "z"; };
struct PKind { using type = uint32_t; static constexpr std::string_view name = "kind"; };
struct KColor { using type = Data::Color; static constexpr std::string_view name = "Color"; };
struct KRadius { using type = float; static constexpr std::string_view name = "Radius"; };
// clang-format on

/// Particles: centers and kinds.
struct Particles : Data::SoA {
    Particles() {
        addCol<PX>();
        addCol<PY>();
        addCol<PZ>();
        addCol<PKind>();
    }
    void add(glm::vec3 center, uint32_t kind) {
        resize(size() + 1);
        span<PX>()[size() - 1] = center.x;
        span<PY>()[size() - 1] = center.y;
        span<PZ>()[size() - 1] = center.z;
        span<PKind>()[size() - 1] = kind;
    }
};

/// Kinds: color and radius, as AtomData has them.
struct Kinds : Data::SoA {
    Kinds() {
        addCol<KColor>();
        addCol<KRadius>();
    }
    void add(Data::Color color, float radius) {
        resize(size() + 1);
        span<KColor>()[size() - 1] = color;
        span<KRadius>()[size() - 1] = radius;
    }
};

/// Domains of a test served as the Nodes package serves them in maintain: deliveries on
/// this thread, GPU completions by progress().
struct Domains {
    explicit Domains(Wgpu::Device& device) : gpu({2}, device, executor, &executor), host({3}, executor, &executor) {
        queue.beginServing();
    }
    ~Domains() {
        gpu.close();
        host.close();
        serveUntil([&] {
            return gpu.drain().status() != Transfer::Completion::Status::Pending &&
                   host.drain().status() != Transfer::Completion::Status::Pending;
        });
        queue.endServing();
    }

    void serve() { gpu.progress(); }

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
    FreeCameraController controller{camera, viewport};
    controller.move = {0, 0, 1};
    TransformController& generic = controller;
    generic.update();
    REQUIRE((camera.transform().position.z < 0.0f), "moved forward along -Z");
    REQUIRE((controller.move == glm::vec3{}), "input is consumed per frame");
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
    OrbitCameraController controller{camera, viewport};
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
    const std::vector<Data::ColumnInfo> particles{{"x", Data::ColumnType::F32}, {"kind", Data::ColumnType::U32}};
    const std::vector<Data::ColumnInfo> kinds{{"Color", Data::ColumnType::Color}, {"Radius", Data::ColumnType::F32}};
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

TEST(Graphics_surfaceNetsOfSphereAndPlane, Lattice::Fixture) {
    const SurfaceGrid grid{.origin = glm::vec3(-1.0f), .cellSize = glm::vec3(0.0625f), .cells = glm::uvec3(32)};
    const auto sphere = [](glm::vec3 p) { return 0.7f - glm::length(p - glm::vec3(0.05f, -0.02f, 0.03f)); };
    const MeshData mesh = surfaceNets(grid, sampleGrid(grid, sphere));
    REQUIRE((!mesh.indices.empty()), "the sphere has a surface");
    checkClosed(mesh, "the sphere net is closed and faces the region");
    float worst = 0.0f;
    for (const MeshVertex& vertex : mesh.vertices) {
        worst = std::max(worst, std::abs(sphere(vertex.position)));
        REQUIRE((glm::dot(vertex.normal, glm::vec3(0.05f, -0.02f, 0.03f) - vertex.position) > 0.0f),
                "normals point inward");
    }
    REQUIRE((worst < 0.2f * 0.0625f), "sphere net vertices lie on the surface");

    const MeshData plane = surfaceNets(grid, sampleGrid(grid, [](glm::vec3 p) { return p.y - 0.3f; }));
    REQUIRE((plane.triangles() == 2 * 31 * 31), "a plane through the grid: a quad per inner crossed edge");
    for (const MeshVertex& vertex : plane.vertices)
        REQUIRE((std::abs(vertex.position.y - 0.3f) < 1e-5f && vertex.normal.y > 0.999f),
                "plane net is flat and faces +y");
}

/// A frame of 64×64 into a texture, read back as RGBA8.
std::vector<uint8_t> drawFrame(Wgpu::Device& device, RenderLayout& layout, Viewport& viewport) {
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
                         .format = layout.depthFormat(),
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
/// every display mode builds its pipeline without validation errors.
void meshIsDrawnAndLit(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        RenderLayout layout{device, Wgpu::TextureFormat::RGBA8Unorm};
        BlinnPhong lighting;
        layout.setLighting(&lighting);
        Camera camera;
        camera.setPosition({0, 0, 3});
        Viewport viewport{layout, camera};
        GpuMesh mesh{device, MeshShapes::sphere(1.0f, 32, 16), "sphere"};
        ShadedMesh renderer{layout};
        Material material;
        MeshObject object{mesh};
        object.setMaterial(&material);
        object.setRenderer(&renderer);
        Light light{.direction = {0, 0, -1}};
        viewport.setObjects({&object});
        viewport.setLights({&light});

        auto pixels = drawFrame(device, layout, viewport);
        const auto at = [&](uint32_t x, uint32_t y) { return pixels[(y * 64 + x) * 4]; };
        REQUIRE((at(32, 32) > 100), "the lit sphere covers the center");
        REQUIRE((at(1, 1) == 0), "corners stay clear");
        viewport.setLights({});
        pixels = drawFrame(device, layout, viewport);
        REQUIRE((at(32, 32) < 50), "without lights only the ambient light is left");

        object.style.triangles = true;
        material.opacity = 0.5f;
        object.style.cullBack = false;
        drawFrame(device, layout, viewport);
        object.style.triangles = false;
        material.opacity = 1.0f;
        for (const char* display : {"shaded-edges", "hidden-removed", "hidden-visible", "wireframe"}) {
            object.style.display = display;
            pixels = drawFrame(device, layout, viewport);
        }
        REQUIRE((at(32, 32) == 0 && at(32 + 31, 32) == 0), "a sphere in wireframe: no faces, no creases inside");
        object.style.display = "hidden-removed";
        pixels = drawFrame(device, layout, viewport);
        REQUIRE((at(32, 32) > 200), "hidden lines removed: faces are filled");
    }
    REQUIRE((device.resources().size() == 0), "mesh resources are released");
    REQUIRE((Wgpu::errorCount() == errors), "mesh pipelines in every mode match the layouts");
}

MeshData readMesh(Wgpu::Device& device, const SdfMesh& mesh) {
    MeshData data;
    data.vertices.resize(mesh.vertexCount());
    data.indices.resize(mesh.indexCount());
    device.readBuffer(*mesh.vertices(), 0, std::as_writable_bytes(std::span(data.vertices)));
    device.readBuffer(*mesh.indices(), 0, std::as_writable_bytes(std::span(data.indices)));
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
        SdfMesh mesh{device, nullptr, 48};
        REQUIRE((mesh.indexCount() == 0), "no boundaries, no surface");
        mesh.set(space, shape.compile());
        REQUIRE((mesh.update()), "arrived boundaries build the net");
        const Boundaries::Cpu::Geometry cpu{shape};
        const SurfaceGrid grid = mesh.grid();
        REQUIRE((grid.cells == glm::uvec3(48)), "the grid covers the space in whole bricks");
        const MeshData expected = surfaceNets(grid, sampleGrid(grid, [&](glm::vec3 p) { return cpu.distance(p); }));
        const MeshData actual = readMesh(device, mesh);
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
        REQUIRE((mesh.activeBricks() < 6 * 6 * 6), "empty bricks are skipped");

        std::vector<MeshEdge> edges(mesh.edgeCount());
        device.readBuffer(*mesh.edges(), 0, std::as_writable_bytes(std::span(edges)));
        REQUIRE((std::ranges::none_of(edges, [](const MeshEdge& e) { return e.second.w == 0; })),
                "a closed net has no boundary");
        // Two closed quad surfaces (the cylinder and the sphere): E = 2V − 8.
        const auto expectedEdges = 2 * int64_t(actual.vertices.size()) - 8;
        REQUIRE((std::abs(int64_t(edges.size()) - expectedEdges) * 200 <= expectedEdges),
                "one edge between neighbouring cells");

        REQUIRE((!mesh.update()), "nothing changed, nothing rebuilt");
        mesh.set(space, (Shape::cylinder(0.37f, 0.57f).rounded(0.17f) - Shape::sphere(0.21f)).compile());
        const uint32_t before = mesh.indexCount();
        REQUIRE((mesh.update() && mesh.indexCount() < before), "new parameters rebuild the net");
        mesh.resolution = 96;
        REQUIRE((mesh.update() && mesh.indexCount() > 2 * before), "a finer grid rebuilds the net");
    }
    REQUIRE((device.resources().size() == 0), "the SDF mesh releases its resources");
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
            RenderLayout layout{device, Wgpu::TextureFormat::BGRA8Unorm};
            Camera camera;
            Viewport viewport{layout, camera};
            TestObject marker{layout, TEST_SHADERS "/circle.wgsl"};
            viewport.setObjects({&marker});
            REQUIRE((viewport.objects().size() == 1), "viewport draws its objects");
            // layout (camera group) + viewport (camera, lights, group) + object (layout,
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
        Transfer::Cpu::Provider host{{1}};
        // The particles as a source publishes them: versions of a table, the drawn columns moved
        // to the GPU as a projection (speed stays behind).
        Data::Table table{{9, 1}, host, 4};
        table.add<PSpeed>();
        const auto px = table.add<PX>();
        const auto py = table.add<PY>();
        const auto pz = table.add<PZ>();
        const auto pkind = table.add<PKind>();
        const auto view = table.projection(px, py, pz, pkind);
        const std::vector<Data::ColumnInfo> columns{{"x", Data::ColumnType::F32},
                                                    {"y", Data::ColumnType::F32},
                                                    {"z", Data::ColumnType::F32},
                                                    {"kind", Data::ColumnType::U32}};
        Transfer::Source kindSource{{9, 2}};
        Particles particles;
        particles.add({0, 0, 0}, 1);
        Kinds kinds;
        kinds.add({255, 0, 0, 255}, 0.8f);
        kinds.add({0, 255, 0, 255}, 0.8f);
        const auto publishTable = [&] {
            if (particles.size() > table.capacity()) table.reserve(8);
            auto write = table.tryWrite();
            REQUIRE(write.has_value());
            write->resize(particles.size());
            std::ranges::copy(particles.span<PX>(), write->column(px).begin());
            std::ranges::copy(particles.span<PY>(), write->column(py).begin());
            std::ranges::copy(particles.span<PZ>(), write->column(pz).begin());
            std::ranges::copy(particles.span<PKind>(), write->column(pkind).begin());
            write->publish();
        };
        publishTable();
        publishBlock(kindSource, host, kinds);
        {
            Transfer::Input particlesIn{table.source(), domains.gpu, {.projection = view.transfer()}},
                kindsIn{kindSource, domains.gpu};
            domains.serveUntil([&] { return particlesIn.latest() && kindsIn.latest(); });
            REQUIRE((particlesIn.latest()->storage().domain() == Transfer::DomainId{2}),
                    "the particles are on the GPU");

            RenderLayout layout{device, Wgpu::TextureFormat::RGBA8Unorm};
            BlinnPhong lighting;
            layout.setLighting(&lighting);
            Camera camera;
            camera.setPosition({0, 0, 3});
            Viewport viewport{layout, camera};
            Light light{.direction = {0, 0, -1}};
            viewport.setLights({&light});
            Spheres spheres{particlesIn, columns, view, &kindsIn, Data::ColumnsBlock{kinds}.schema()};
            REQUIRE((!spheres.bind(Spheres::Value::Kind, "kind") &&
                     !spheres.bind(Spheres::Value::Color, "table.Color") &&
                     !spheres.bind(Spheres::Value::Radius, "table.Radius")),
                    "kind, color and radius bound by name");
            REQUIRE((spheres.bind(Spheres::Value::Color, "table.Radius").has_value() && spheres.color == "table.Color"),
                    "a column of another type is refused, the binding stays");
            spheres.radiusScale() = 1.0f;
            viewport.setObjects({&spheres});
            drawFrame(device, layout, viewport);
            REQUIRE((spheres.count() == 0), "no renderer, nothing drawn");

            ImpostorSpheres renderer{layout};
            spheres.setRenderer(&renderer);
            auto pixels = drawFrame(device, layout, viewport);
            REQUIRE((spheres.count() > 0 && green(pixels)), "kind 1 picks the second row of the table");

            // The material tints every sphere: green × red is dark, a red material on white is red.
            Material redMaterial{.color = {1, 0, 0}, .params = {0.0f, 32.0f, 0.0f, 0.0f}}; // no highlight
            spheres.setMaterial(&redMaterial);
            pixels = drawFrame(device, layout, viewport);
            REQUIRE((pixels[Center] < 20 && pixels[Center + 1] < 20), "the color of the kind × the material");
            REQUIRE((!spheres.bind(Spheres::Value::Color, "")), "no color attribute");
            REQUIRE(red(drawFrame(device, layout, viewport)), "the material alone");
            spheres.setMaterial(nullptr);
            REQUIRE((!spheres.bind(Spheres::Value::Color, "table.Color")), "color by kind again");

            // Another lighting model: the program is rebuilt, the object and its inputs stay.
            BlinnPhong other;
            layout.setLighting(&other);
            REQUIRE(green(drawFrame(device, layout, viewport)), "a new lighting model draws the same spheres");
            layout.setLighting(nullptr);
            drawFrame(device, layout, viewport);
            REQUIRE((spheres.count() == 0), "without a lighting model nothing is lit or drawn");
            layout.setLighting(&lighting);

            // Five particles: the table grows, its columns move, the projection follows them.
            const auto before = particlesIn.latest()->storage().layout();
            particles.add({5, 5, 0}, 0);
            particles.add({-5, 5, 0}, 0);
            particles.add({5, -5, 0}, 0);
            particles.add({-5, -5, 0}, 0);
            particles.span<PKind>()[0] = 0;
            publishTable();
            domains.serveUntil([&] { return particlesIn.latest()->storage().layout() != before; });
            REQUIRE((!particlesIn.error()), "the input follows a new layout");
            pixels = drawFrame(device, layout, viewport);
            REQUIRE((spheres.count() == 8 && red(pixels)),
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
            for (auto* input : {&particlesIn, &kindsIn}) input->close();
            domains.serve();
            REQUIRE((!particlesIn.idle()), "retirement waits for an encoded draw");
            frame.submit();
            domains.serveUntil([&] { return particlesIn.idle() && kindsIn.idle(); });
        }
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
        auto done = std::make_shared<Transfer::CompletionSource>();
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
            SdfMesh mesh{device, &boundaries, 32};
            REQUIRE((!mesh.update() && mesh.indexCount() == 0), "nothing published, no surface");
            publishShape(Boundaries::Shape::sphere(0.61f));
            domains.serveUntil([&] { return bool(boundaries.latest()); });
            REQUIRE((mesh.update() && mesh.indexCount() > 0), "published boundaries build the net");
            const auto sphere = mesh.indexCount();
            REQUIRE((!mesh.update()), "the same version is not rebuilt");
            publishShape(Boundaries::Shape::sphere(0.83f));
            bool rebuilt = false;
            domains.serveUntil([&] { return rebuilt = rebuilt || mesh.update(); });
            REQUIRE((mesh.indexCount() > sphere), "a new shape rebuilds the net");
        }
        boundaries.close();
        domains.serveUntil([&] { return boundaries.idle(); });
    }
    REQUIRE((device.pendingCallbacks() == 0 && device.resources().size() == 0));
    REQUIRE((Wgpu::errorCount() == errors), "the walls of published boundaries are valid");
}
