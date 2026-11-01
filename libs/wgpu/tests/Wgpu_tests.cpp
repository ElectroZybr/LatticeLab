#include <lattice-test/Tests.hpp>
// Registry logic always; device and resources only when an adapter is available.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <wgpu/ShaderFile.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/GpuSoA.hpp>
#include <wgpu/Kernel.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/Timer.hpp>

namespace {

TEST(Wgpu_registryTracksLiveResources, Lattice::Fixture) {
    Wgpu::ResourceRegistry registry;
    const auto a = registry.add("Buffer", "uniform", 64);
    const auto b = registry.add("Shader", "scene", 0);
    REQUIRE((registry.size() == 2 && registry.bytes() == 64), "two live resources");
    registry.remove(a);
    const auto rows = registry.snapshot();
    REQUIRE((rows.size() == 1 && rows[0].id == b && rows[0].label == "scene"), "snapshot after removal");
    REQUIRE((registry.report().find("1 live, 0 bytes") != std::string::npos), "report summary");
}

std::string triangleShader() { return Wgpu::readShader(WGPU_TESTS_SHADERS "/triangle.wgsl"); }

// clang-format off
struct PosX { using type = float; };
struct PosY { using type = float; };
struct Kind { using type = uint8_t; };
// clang-format on

template<class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

void gpuSoAMirrorsCpuTable(Wgpu::Device& device) {
    Data::SoA atoms;
    atoms.addCol<PosX>();
    atoms.addCol<Kind>();
    atoms.addCol<PosY>();
    atoms.resize(3);
    REQUIRE((atoms.bytes().size() % 4 == 0), "SoA block is whole words");

    Wgpu::GpuSoA table{device, "atoms"};
    REQUIRE((table.wanted()), "an empty table wants the first upload");
    table.upload(atoms);
    const auto first = table.generation();
    REQUIRE((table.rows() == 3 && table.columns() == 3), "schema follows the source");
    REQUIRE((table.column(1).type().is<uint8_t>() && table.column(2).size() == 3), "column views");
    REQUIRE((table.offset(atoms.column(2).name()) == atoms.columnOffset(2)), "same layout as the source");
    REQUIRE((!table.wanted()), "upload is pending until read");

    atoms.at<PosX>(1) = 7.5f;
    table.upload(atoms);
    bool seen = false, same = false;
    table.read([&](const Wgpu::GpuSoA::View& view) {
        seen = view.rows == 3 && view.generation == first && view.buffer.size() >= atoms.bytes().size();
        const auto copy = device.readBuffer(view.buffer, 0, atoms.bytes().size());
        same = std::equal(copy.begin(), copy.end(), atoms.bytes().begin());
    });
    REQUIRE((same), "the GPU block is a byte copy of the CPU block");
    REQUIRE((seen && table.wanted()), "read takes the upload");

    atoms.at<PosX>(0) = 1.0f;
    table.upload(atoms);
    REQUIRE((table.generation() == first), "same layout keeps the buffer");
    atoms.resize(100);
    table.upload(atoms);
    REQUIRE((table.generation() != first && table.rows() == 100), "growth recreates the buffer");

    REQUIRE((throws([&] { (void)table.column(0).values<float>(); })), "no host access to GPU columns");
    REQUIRE((throws([&] { table.addRow(1.0f, uint8_t{1}, 2.0f); })), "no host writes");
    REQUIRE((throws([&] { (void)table.offset("missing"); })), "unknown column");

    // GPU-owned table: columns and growth on the device, rows are kept by a GPU copy.
    Wgpu::GpuSoA owned{device, "owned"};
    owned.addColumn("x", Lattice::tableType<float>());
    owned.resize(10);
    const auto before = owned.generation();
    owned.addColumn("kind", Lattice::tableType<uint32_t>());
    owned.resize(1000);
    REQUIRE((owned.rows() == 1000 && owned.columns() == 2 && owned.generation() != before), "GPU-owned growth");
    REQUIRE((owned.offset("kind") % 4 == 0), "GPU-owned offsets are word aligned");

    // Writer thread uploads while this thread submits frames.
    std::thread writer([&] {
        for (int i = 0; i < 200; ++i) {
            atoms.at<PosY>(0) = float(i);
            table.upload(atoms);
        }
    });
    for (int i = 0; i < 200; ++i) {
        table.read([](const Wgpu::GpuSoA::View&) {});
        Wgpu::CommandList commands{device};
        commands.submit();
    }
    writer.join();
}

void layoutsAndTexturesOnDevice(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        const std::array<Wgpu::LayoutEntry, 2> entries{
            {{.binding = 0, .type = Wgpu::BindingType::Uniform},
             {.binding = 1, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex}}};
        Wgpu::BindingLayout layout{device, entries, "camera+data"};
        Wgpu::Buffer camera{
            device,
            {.size = 64, .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination, .label = "camera"}};
        Wgpu::Buffer data{
            device,
            {.size = 16, .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination, .label = "data"}};
        const std::array bindings{Wgpu::Binding{.binding = 0, .buffer = &camera},
                                  Wgpu::Binding{.binding = 1, .buffer = &data}};
        Wgpu::BindingSet set{device, layout, bindings};

        Wgpu::Texture depth{device,
                            {.width = 64,
                             .height = 32,
                             .format = Wgpu::TextureFormat::Depth32Float,
                             .usage = Wgpu::TextureUsage::RenderAttachment,
                             .label = "depth"}};
        REQUIRE((depth.view() && depth.width() == 64 && depth.format() == Wgpu::TextureFormat::Depth32Float),
                "texture has a view");
        Wgpu::CommandList commands{device};
        commands.submit();
    }
    REQUIRE((Wgpu::errorCount() == errors), "explicit layouts, bind groups and textures are valid");
    REQUIRE((device.resources().size() == 0), "layouts and textures are released");
}

std::string doubleShader() { return Wgpu::readShader(WGPU_TESTS_SHADERS "/double.wgsl"); }

void computeDoublesAnArray(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        constexpr size_t count = 1000; // not a multiple of the workgroup size
        std::vector<float> values(count);
        for (size_t i = 0; i < count; ++i) values[i] = float(i);
        Wgpu::Buffer data{
            device,
            {.size = count * sizeof(float),
             .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource,
             .label = "data"}};
        device.writeBuffer(data, 0, std::as_bytes(std::span(values)));

        const std::array<Wgpu::LayoutEntry, 1> entries{
            {{.binding = 0, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute}}};
        Wgpu::BindingLayout layout{device, entries, "data"};
        const Wgpu::Binding binding{.binding = 0, .buffer = &data};
        Wgpu::BindingSet set{device, layout, std::span(&binding, 1)};
        Wgpu::Shader shader{device, {.source = doubleShader(), .label = "double"}};
        Wgpu::ComputePipeline pipeline{device, shader, {.layouts = {&layout}, .label = "double"}};

        Wgpu::CommandList commands{device};
        {
            Wgpu::ComputePass pass{commands};
            pass.setPipeline(pipeline);
            pass.setBindings(0, set);
            pass.dispatch(Wgpu::workgroups(count, 64));
            REQUIRE((throws([&] { commands.submit(); })), "submit waits for the open pass");
        }
        commands.submit();

        const auto bytes = device.readBuffer(data, 0, count * sizeof(float));
        const auto* doubled = reinterpret_cast<const float*>(bytes.data());
        bool all = true;
        for (size_t i = 0; i < count; ++i) all &= doubled[i] == 2.0f * float(i);
        REQUIRE((all), "every element doubled, the tail of the last workgroup included");
        REQUIRE((device.readBuffer(data, 4, 8).size() == 8), "partial read");
        REQUIRE((throws([&] { device.readBuffer(data, 2, 4); })), "unaligned read is rejected");
    }
    REQUIRE((Wgpu::errorCount() == errors), "compute pipeline, pass and readback are valid");
}

void timerMeasuresPasses(Wgpu::Device& device) {
    const auto errors = Wgpu::errorCount();
    {
        Wgpu::Timer timer{device, 2, "test"};
        if (!timer.available()) {
            std::cout << "Wgpu: " << timer.unavailableReason() << ", timer checks skipped\n";
            return;
        }
        constexpr size_t count = 1 << 21; // 32768 groups of 64: under the 65535 limit
        Wgpu::Buffer data{device,
                          {.size = count * sizeof(float), .usage = Wgpu::BufferUsage::Storage, .label = "data"}};
        const std::array<Wgpu::LayoutEntry, 1> entries{
            {{.binding = 0, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute}}};
        Wgpu::BindingLayout layout{device, entries, "data"};
        const Wgpu::Binding binding{.binding = 0, .buffer = &data};
        Wgpu::BindingSet set{device, layout, std::span(&binding, 1)};
        Wgpu::Shader shader{device, {.source = doubleShader(), .label = "double"}};
        Wgpu::ComputePipeline pipeline{device, shader, {.layouts = {&layout}, .label = "double"}};

        // Three passes into a timer of two intervals: the third runs untimed.
        const auto started = std::chrono::steady_clock::now();
        Wgpu::CommandList commands{device};
        for (int i = 0; i < 3; ++i) {
            Wgpu::ComputePass pass{commands, "double", &timer};
            pass.setPipeline(pipeline);
            pass.setBindings(0, set);
            pass.dispatch(Wgpu::workgroups(count, 64));
        }
        const uint32_t copy = timer.begin(commands, "copy");
        timer.end(commands, copy);
        commands.submit();
        device.wait();
        const double wall =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - started).count();

        const auto intervals = timer.read();
        REQUIRE((intervals.size() == 2 && intervals[0].name == "double"), "intervals by name");
        REQUIRE((intervals[0].count == 2 && intervals[0].skipped == 1), "a full timer skips and counts");
        REQUIRE((intervals[0].nanoseconds > 0 && intervals[0].nanoseconds < wall), "GPU time within the wall");
        REQUIRE((intervals[1].count == 0 && intervals[1].skipped == 1), "no room for the copy interval");
        REQUIRE((timer.read()[0].count == 0), "read starts over");
    }
    REQUIRE((Wgpu::errorCount() == errors), "timestamp queries are valid");
}

bool resourcesRegisterOnDevice() {
    Wgpu::Instance instance;
    Wgpu::Device* device = nullptr;
    try {
        device = new Wgpu::Device(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    {
        Wgpu::Buffer uniform{
            *device,
            {.size = 16, .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination, .label = "scale"}};
        Wgpu::Shader shader{*device, {.source = triangleShader(), .label = "triangle"}};
        const std::array<Wgpu::LayoutEntry, 1> entries{{{.binding = 0, .type = Wgpu::BindingType::Uniform}}};
        Wgpu::BindingLayout layout{*device, entries, "scale"};
        const Wgpu::Binding binding{.binding = 0, .buffer = &uniform};
        Wgpu::BindingSet bindings{*device, layout, std::span(&binding, 1)};
        REQUIRE((device->resources().size() == 4 && device->resources().bytes() == 16), "resources are tracked");
        const float scale[4] = {1, 1, 1, 1};
        device->writeBuffer(uniform, 0, std::as_bytes(std::span(scale)));
        Wgpu::CommandList commands{*device};
        commands.submit();
    }
    REQUIRE((device->resources().size() == 0), "RAII resources unregister");
    // The adapter's limits, not WebGPU's defaults: room for tables of millions of rows.
    const auto limits = device->limits();
    REQUIRE((limits.maxStorageBinding >= (128ull << 20) && limits.maxBufferSize >= (256ull << 20)), "device limits");
    std::cout << "Wgpu: limits — buffer " << (limits.maxBufferSize >> 20) << " MiB, storage binding "
              << (limits.maxStorageBinding >> 20) << " MiB, " << limits.maxWorkgroupsPerDimension << " workgroups\n";
    layoutsAndTexturesOnDevice(*device);
    computeDoublesAnArray(*device);
    timerMeasuresPasses(*device);
    gpuSoAMirrorsCpuTable(*device);
    REQUIRE((device->resources().size() == 0), "GpuSoA releases its buffers");
    delete device;
    return true;
}
}

TEST(Wgpu_resourcesRegisterOnDevice, Lattice::Fixture) { (void)resourcesRegisterOnDevice(); }

// A kernel binds what its shader declares: types, order and the workgroup size come from the WGSL.
TEST(Wgpu_kernelReadsItsBindingsFromTheShader, Lattice::Fixture) {
    const std::string source = R"(
const WORKGROUP: u32 = 128u;
@group(0) @binding(2) var<storage, read_write> out: array<f32>;
@group(0) @binding(0) var<uniform> params: vec4<u32>;
@group(0)@binding(1) var<storage> points: array<f32>;
@compute @workgroup_size(WORKGROUP)
fn forces(@builtin(global_invocation_id) id: vec3<u32>) {}
@compute @workgroup_size(32, 1)
fn main() {})";
    const auto entries = Wgpu::computeBindings(source);
    REQUIRE((entries.size() == 3 && entries[0].type == Wgpu::BindingType::Uniform &&
             entries[1].type == Wgpu::BindingType::ReadOnlyStorage && entries[2].type == Wgpu::BindingType::Storage),
            "uniform, storage read by default, read_write — in binding order");
    REQUIRE((Wgpu::workgroupSize(source, "forces") == 128 && Wgpu::workgroupSize(source, "main") == 32),
            "a const or a number, of the asked entry point");
    const auto rejects = [](auto&& call) {
        try {
            call();
        } catch (const Lattice::ExceptionBase&) { return true; }
        return false;
    };
    REQUIRE(rejects([] { Wgpu::computeBindings("@group(1) @binding(0) var<uniform> u: f32;"); }), "group 0 only");
    REQUIRE(rejects([] {
        Wgpu::computeBindings("@group(0) @binding(0) var<uniform> a: f32; @group(0) @binding(0) var<uniform> b: f32;");
    }));
    REQUIRE(rejects([&] { Wgpu::workgroupSize(source, "missing"); }), "no such entry point");
}
