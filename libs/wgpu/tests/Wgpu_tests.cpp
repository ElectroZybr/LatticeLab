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
#include <lattice-tools/Exception.hpp>
#include <wgpu/ShaderFile.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Kernel.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderSpec.hpp>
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

template<class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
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
        REQUIRE((intervals[0].startNs == 0.0 && intervals[0].endNs > intervals[0].startNs && intervals[0].endNs < wall),
                "relative pass range [startNs, endNs] spans the timed GPU work");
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
    REQUIRE((device->resources().size() == 0), "every resource is released");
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

// A large write goes in chunks through recycled staging buffers: every byte lands at its offset, also when the
// buffers come back for the next write, and the pieces of one write keep their order with later work.
TEST(Wgpu_largeWritesThroughStagingKeepEveryByte, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> device;
    try {
        device = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = Wgpu::errorCount();
    {
        constexpr uint64_t offset = 1024;
        constexpr size_t count = (20u << 20) / sizeof(uint32_t) + 3; // not a whole number of chunks
        Wgpu::Buffer data{*device,
                          {.size = offset + count * sizeof(uint32_t),
                           .usage = Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource,
                           .label = "large"}};
        std::vector<uint32_t> values(count);
        for (uint32_t round = 0; round < 3; ++round) {
            for (size_t i = 0; i < count; ++i) values[i] = uint32_t(i) * 7 + round;
            device->writeBuffer(data, offset, std::as_bytes(std::span(values)));
            std::vector<uint32_t> back(count);
            device->readBuffer(data, offset, std::as_writable_bytes(std::span(back)));
            REQUIRE((back == values), "the buffer holds the last write, also through recycled staging");
        }
    }
    REQUIRE((Wgpu::errorCount() == errors), "staged writes are valid");
    REQUIRE((device->resources().size() == 0), "staging buffers are the device's own, not registered resources");
}

TEST(Wgpu_shaderSpecAndDynamicUniformOffset, Lattice::Fixture) {
    const auto gen = []() -> std::string {
        return R"(
const SCALE: u32 = 2u;
struct Params { factor: f32 };
@group(0) @binding(0) var<storage, read_write> data: array<f32>;
@group(0) @binding(1) var<uniform> params: Params;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x < arrayLength(&data)) { data[id.x] = data[id.x] * params.factor; }
})";
    };
    const Wgpu::ShaderSpec validSpec{
        .workgroupSize = 64, .constants = {{"SCALE", 2}}, .sourceGenerator = gen, .customKey = "dyn-scale"};
    REQUIRE((validSpec.cacheKey() == "dyn-scale" && !validSpec.load().source.empty()));
    const Wgpu::ShaderSpec badConst{
        .workgroupSize = 64, .constants = {{"SCALE", 3}}, .sourceGenerator = gen, .customKey = "dyn-scale-bad"};
    REQUIRE(throws([&] { (void)badConst.load(); }), "mismatched shader constant throws");
    const Wgpu::ShaderSpec badWg{.workgroupSize = 32, .sourceGenerator = gen, .customKey = "dyn-scale-wg"};
    REQUIRE(throws([&] { (void)badWg.load(); }), "mismatched workgroup size throws");

    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> device;
    try {
        device = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = Wgpu::errorCount();
    {
        const uint32_t align = std::max<uint32_t>(256, device->limits().minUniformBufferOffsetAlignment);
        Wgpu::Buffer data{
            *device,
            {.size = 16,
             .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource,
             .label = "dyn-data"}};
        Wgpu::Buffer ring{*device,
                          {.size = size_t(align) * 2,
                           .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                           .label = "dyn-ring"}};
        const std::array<float, 4> init{1.0f, 2.0f, 3.0f, 4.0f};
        device->writeBuffer(data, 0, std::as_bytes(std::span(init)));
        const float f0 = 2.0f, f1 = 5.0f;
        device->writeBuffer(ring, 0, std::as_bytes(std::span(&f0, 1)));
        device->writeBuffer(ring, align, std::as_bytes(std::span(&f1, 1)));

        const std::array<Wgpu::LayoutEntry, 2> entries{
            {{.binding = 0, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
             {.binding = 1,
              .type = Wgpu::BindingType::Uniform,
              .visibility = Wgpu::ShaderStage::Compute,
              .dynamicOffset = true}}};
        Wgpu::BindingLayout layout{*device, entries, "dyn-layout"};
        const std::array bindings{Wgpu::Binding{.binding = 0, .buffer = &data},
                                  Wgpu::Binding{.binding = 1, .buffer = &ring, .offset = 0, .size = align}};
        Wgpu::BindingSet set{*device, layout, bindings};
        Wgpu::Shader shader{*device, validSpec.load()};
        Wgpu::ComputePipeline pipeline{*device, shader, {.layouts = {&layout}, .label = "dyn-pipe"}};

        Wgpu::CommandList commands{*device};
        {
            Wgpu::ComputePass pass{commands};
            pass.setPipeline(pipeline);
            const uint32_t off0 = 0, off1 = align;
            pass.setBindings(0, set, std::span(&off0, 1));
            pass.dispatch(1);
            pass.setBindings(0, set, std::span(&off1, 1));
            pass.dispatch(1);
        }
        commands.submit();
        std::array<float, 4> out{};
        device->readBuffer(data, 0, std::as_writable_bytes(std::span(out)));
        REQUIRE((out[0] == 10.0f && out[1] == 20.0f && out[2] == 30.0f && out[3] == 40.0f),
                "both dynamic uniform offsets applied without rebuilding bind group");
    }
    REQUIRE((Wgpu::errorCount() == errors), "dynamic uniform offsets are valid");
    REQUIRE((device->resources().size() == 0), "no GPU leaks");
}
