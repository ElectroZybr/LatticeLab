#include <lattice-test/Tests.hpp>
// The GPU backend against the CPU one on the same data; skipped without an adapter.
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <iostream>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <boundariescpu/Geometry.hpp>
#include <boundarieswgpu/Codegen.hpp>
#include <boundarieswgpu/GeometrySource.hpp>
#include <boundarieswgpu/GpuGeometry.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Kernel.hpp>
#include <wgpu/ShaderFile.hpp>

using namespace Boundaries;
namespace Gpu = Boundaries::Wgpu;

namespace {

/// Random points in [-span, span]^3 as columns of `capacity` rows: the tail past `rows` is
/// unused, as in a part that is not full.
struct Points {
    size_t rows, capacity;
    std::vector<float> x, y, z;

    Points(size_t rows, size_t capacity, float span, unsigned seed)
        : rows(rows), capacity(capacity), x(capacity), y(capacity), z(capacity) {
        std::mt19937 random(seed);
        std::uniform_real_distribution<float> coordinate(-span, span);
        for (auto* column : {&x, &y, &z})
            for (float& value : std::span(*column).first(rows)) value = coordinate(random);
    }
    /// A field of a part: columns x, y, z one after another.
    void upload(::Wgpu::Device& device, ::Wgpu::Buffer& field) const {
        device.writeBuffer(field, 0, std::as_bytes(std::span(x)));
        device.writeBuffer(field, capacity * sizeof(float), std::as_bytes(std::span(y)));
        device.writeBuffer(field, 2 * capacity * sizeof(float), std::as_bytes(std::span(z)));
    }
    std::vector<float> distances(const Cpu::Geometry& geometry) const {
        std::vector<float> result(rows);
        geometry.evaluate(std::span(x).first(rows), std::span(y).first(rows), std::span(z).first(rows), result);
        return result;
    }
};

::Wgpu::BufferDesc fieldDesc(size_t capacity) {
    return {.size = 3 * capacity * sizeof(float),
            .usage = ::Wgpu::BufferUsage::Storage | ::Wgpu::BufferUsage::CopyDestination,
            .label = "points"};
}

/// Distances of `rows` points of a field (columns x, y, z of `capacity` floats) by the GPU
/// geometry machine: interpreted, as the walls run it, or generated, as SdfMesh does.
std::vector<float> gpuDistances(const Gpu::GpuGeometry& geometry, Gpu::DistanceSource source,
                                const ::Wgpu::Buffer& points, size_t capacity, size_t rows) {
    auto& device = geometry.device();
    ::Wgpu::Kernel kernel{device,
                          {.source = Gpu::geometrySource() + source(geometry.program(), "pointDistance") +
                                     ::Wgpu::readShader(BOUNDARIES_TESTS_SHADERS "/Distances.wgsl"),
                           .label = "distances"}};
    ::Wgpu::Buffer out{device,
                       {.size = rows * sizeof(float),
                        .usage = ::Wgpu::BufferUsage::Storage | ::Wgpu::BufferUsage::CopySource,
                        .label = "distances"}};
    const std::array<uint32_t, 4> offsets{uint32_t(rows), 0, uint32_t(capacity), uint32_t(2 * capacity)};
    ::Wgpu::Buffer params{device,
                          {.size = sizeof(offsets),
                           .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination,
                           .label = "distances/params"}};
    device.writeBuffer(params, 0, std::as_bytes(std::span(offsets)));
    const std::array bindings{
        ::Wgpu::Binding{.binding = 0, .buffer = &geometry.code()}, ::Wgpu::Binding{.binding = 1, .buffer = &points},
        ::Wgpu::Binding{.binding = 2, .buffer = &out}, ::Wgpu::Binding{.binding = 3, .buffer = &params}};
    ::Wgpu::CommandList commands{device};
    kernel.record(commands, rows, bindings);
    commands.submit();
    std::vector<float> result(rows);
    device.readBuffer(out, 0, std::as_writable_bytes(std::span(result)));
    return result;
}

float maxDifference(std::span<const float> a, std::span<const float> b) {
    float worst = 0;
    for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

const auto quarter = glm::angleAxis(glm::radians(90.0f), glm::normalize(glm::vec3(1, 1, 0)));

/// Every primitive and operation alone, then combined.
std::vector<std::pair<const char*, Shape>> shapes() {
    std::vector<std::pair<const char*, Shape>> list;
    list.emplace_back("sphere", Shape::sphere(1.2f));
    list.emplace_back("box", Shape::box({1, 0.7f, 1.4f}));
    list.emplace_back("capsule", Shape::capsule({-1, 0, 0}, {1, 0.5f, 0}, 0.4f));
    list.emplace_back("cylinder", Shape::cylinder(0.8f, 1.1f));
    list.emplace_back("half-space", Shape::halfSpace({0.3f, 1, 0.2f}, 0.5f));
    list.emplace_back("infinite cylinder", Shape::infiniteCylinder(0.9f));
    list.emplace_back("union", Shape::sphere(1) | std::move(Shape::box({0.5f, 0.5f, 0.5f})).translated({1, 0, 0}));
    list.emplace_back("intersection", Shape::sphere(1.3f) & Shape::box({1, 1, 1}));
    list.emplace_back("subtraction", Shape::box({1.5f, 1.5f, 1.5f}) - Shape::sphere(1));
    list.emplace_back(
        "smooth union",
        Shape::smoothUnion(Shape::sphere(0.8f), std::move(Shape::sphere(0.8f)).translated({1.2f, 0, 0}), 0.5f));
    list.emplace_back("round", std::move(Shape::box({0.8f, 0.8f, 0.8f})).rounded(0.2f));
    list.emplace_back("shell", std::move(Shape::sphere(1.2f)).shell(0.15f));
    list.emplace_back("transforms", std::move(std::move(Shape::box({1, 0.3f, 0.5f})).rotated(quarter).scaled(1.5f))
                                        .translated({0.2f, -0.3f, 0.1f}));
    list.emplace_back(
        "tube with mixer",
        Shape::capsule({0, -2, 0}, {0, 2, 0}, 1.8f) -
            std::move(Shape::smoothUnion(Shape::capsule({0, -1, 0}, {0, 2.5f, 0}, 0.2f),
                                         std::move(Shape::box({1, 0.2f, 0.15f})).translated({0, -1, 0}), 0.2f))
                .rounded(0.05f));
    return list;
}

// Columns start at multiples of the capacity, not of the row count.
void distancesMatchTheCpu(::Wgpu::Device& device) {
    const Points points{4096, 4096 + 37, 2.5f, 3};
    ::Wgpu::Buffer field{device, fieldDesc(points.capacity)};
    points.upload(device, field);
    // The interpreting machine and the code generated for each program's structure.
    for (auto [source, how] :
         {std::pair{&Gpu::interpretedDistance, "interpreted"}, std::pair{&Gpu::generateDistance, "generated"}})
        for (auto& [name, shape] : shapes()) {
            const Cpu::Geometry cpu{shape};
            const Gpu::GpuGeometry geometry{device, shape.compile()};
            const auto got = gpuDistances(geometry, source, field, points.capacity, points.rows);
            const float worst = maxDifference(got, points.distances(cpu));
            REQUIRE((worst < 1e-5f),
                    std::string(how) + " distances of " + name + ": max difference " + std::to_string(worst));
        }
}

/// The generated face against Cpu::Geometry::face; a point on the line between two faces may go either way.
void facesMatchTheCpu(::Wgpu::Device& device) {
    const Points points{4096, 4096, 2.5f, 7};
    ::Wgpu::Buffer field{device, fieldDesc(points.capacity)};
    points.upload(device, field);
    const auto asFloat = [](const Program& program, std::string_view name) {
        return Gpu::generateFace(program, "pointFace") +
               std::format("fn {}(p: vec3<f32>) -> f32 {{ return f32(pointFace(p)); }}\n", name);
    };
    for (auto& [name, shape] : shapes()) {
        const Cpu::Geometry cpu{shape};
        const Gpu::GpuGeometry geometry{device, shape.compile()};
        const auto got = gpuDistances(geometry, asFloat, field, points.capacity, points.rows);
        size_t differ = 0;
        for (size_t i = 0; i < points.rows; ++i)
            if (uint32_t(got[i]) != cpu.face({points.x[i], points.y[i], points.z[i]})) ++differ;
        REQUIRE((differ <= points.rows / 1000),
                std::string("faces of ") + name + ": " + std::to_string(differ) + " points differ");
    }
}

/// More rows than one dimension of workgroups holds (65535 × 64 = 4.19M): the 2D grid
/// covers every row, the tail included.
void manyRowsAreCovered(::Wgpu::Device& device) {
    constexpr size_t n = 5'000'000;
    const Points points{n, n, 2.5f, 5};
    ::Wgpu::Buffer field{device, fieldDesc(n)};
    points.upload(device, field);
    const Shape shape = Shape::sphere(1.2f);
    const Gpu::GpuGeometry geometry{device, shape.compile()};
    const auto got = gpuDistances(geometry, Gpu::interpretedDistance, field, n, n);
    const float worst = maxDifference(got, points.distances(Cpu::Geometry{shape}));
    REQUIRE((worst < 1e-5f), "5M distances: max difference " + std::to_string(worst));
    REQUIRE((::Wgpu::workgroupGrid(n, 64).y == 2), "5M rows fold into two rows of workgroups");
}

void deepProgramsAreRejected(::Wgpu::Device& device) {
    // a | (b | (c | ...)): the code is a b c ... U U U, every sphere stays on the stack.
    std::vector<Shape> leaves;
    for (int i = 0; i < 17; ++i) leaves.push_back(Shape::sphere(1));
    Shape tree = std::move(leaves.back());
    leaves.pop_back();
    while (!leaves.empty()) {
        tree = std::move(leaves.back()) | std::move(tree);
        leaves.pop_back();
    }
    bool thrown = false;
    try {
        Gpu::GpuGeometry geometry{device, tree.compile()};
    } catch (const Lattice::ExceptionBase&) { thrown = true; }
    REQUIRE((tree.compile().depth > Gpu::MaxDepth && thrown), "a program deeper than the GPU stack is rejected");
}

}

// One test binary for the model and every backend.
TEST(Boundaries_wgpuMatchesTheCpu, Lattice::Fixture) {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    try {
        device = std::make_unique<::Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = ::Wgpu::errorCount();
    distancesMatchTheCpu(*device);
    facesMatchTheCpu(*device);
    manyRowsAreCovered(*device);
    deepProgramsAreRejected(*device);
    REQUIRE((::Wgpu::errorCount() == errors), "no GPU validation errors");
    REQUIRE((device->resources().size() == 0), "every GPU resource is released");
    std::cout
        << "Boundaries.wgpu: distances and faces of every primitive and operation (interpreted and generated), 5M rows "
           "and depth limit match the CPU\n";
}
