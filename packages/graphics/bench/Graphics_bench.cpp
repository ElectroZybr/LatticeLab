// Frame costs of scene objects on the GPU: `xmake run Graphics.bench [name or group]`.
// A frame is recorded, submitted and waited for; its GPU time comes from timestamps of the
// render pass. Mesh: a lit torus of N triangles. BoundaryMesher: the mesh of the demo
// container with N cells along the box, its build and a frame near its wall.
// BoundaryAnalytic: a rounded cube/capsule union, its rebuild and three line modes.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <boundaries/Shape.hpp>
#include <boundaries/Space.hpp>
#include <boundariescpu/Domain.hpp>
#include <graphics/objects/Camera.hpp>
#include <graphics/GpuMesh.hpp>
#include <graphics/objects/Light.hpp>
#include <graphics/objects/MeshObject.hpp>
#include <graphics/renderers/ShadedMesh.hpp>
#include <graphics/MeshShapes.hpp>
#include <graphics/BoundaryMesher.hpp>
#include <graphics/LightingModel.hpp>
#include <graphics/RenderLayout.hpp>
#include <graphics/RenderPass.hpp>
#include <graphics/Scene.hpp>
#include <graphics/Viewport.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Timer.hpp>

using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;

namespace {

/// One device for the whole run.
Wgpu::Device& device() {
    static Wgpu::Instance instance;
    static Wgpu::Device device{instance};
    return device;
}

/// The container drawn by the Graphics demo: a rounded cylinder minus a sphere joined
/// with a bar, in the box [-2, 2]³.
Boundaries::Program container() {
    using Boundaries::Shape;
    const auto vessel = Shape::cylinder(1.4f, 1.4f).rounded(0.3f);
    const auto obstacle =
        Shape::smoothUnion(Shape::sphere(0.5f), Shape::capsule({-1.2f, 0.0f, 0.0f}, {1.2f, 0.0f, 0.0f}, 0.15f), 0.25f);
    return (vessel - obstacle).compile();
}

/// A frame target (color, depth) with one viewport, its camera and lights; a frame is
/// recorded, submitted and waited for, the pass time comes from the timer.
struct Target {
    explicit Target(glm::uvec2 size)
        : size(size), scene(device(), Wgpu::TextureFormat::RGBA8Unorm), layout(scene.layout()),
          color(device(), {.width = size.x,
                           .height = size.y,
                           .format = Wgpu::TextureFormat::RGBA8Unorm,
                           .usage = Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource,
                           .label = "bench/color"}),
          depth(device(), {.width = size.x,
                           .height = size.y,
                           .format = Wgpu::TextureFormat::Depth32Float,
                           .usage = Wgpu::TextureUsage::RenderAttachment,
                           .label = "bench/depth"}),
          viewport(scene), timer(device(), 1024, "bench/frame") {
        layout.setLighting(&lighting);
        scene.setLights({&sun, &fill});
        viewport.setCamera(&camera);
    }

    void draw(Trace& trace) {
        Wgpu::CommandList commands{device()};
        {
            auto prepare = trace.span(Phase::Prepare);
            RenderPass pass{commands, color, {0, 0, 0, 1}, &depth, timer.renderPass("frame")};
            viewport.render(pass, size);
        }
        {
            auto issue = trace.span(Phase::Issue);
            commands.submit();
        }
        {
            auto complete = trace.span(Phase::Complete);
            device().wait();
        }
        trace.deferIntervals(timer);
    }

    glm::uvec2 size;
    BlinnPhong lighting;
    Scene scene;
    RenderLayout& layout;
    Wgpu::Texture color, depth;
    Camera camera;
    Light sun{.direction = {-0.4f, -1.0f, -0.6f}};
    Light fill{.intensity = 0.35f, .direction = {0.7f, 0.2f, 0.5f}};
    Viewport viewport;
    Wgpu::Timer timer;
};

}

namespace {

/// A torus of N triangles (√N segments and sides) filling a 1920×1080 frame; one per point N.
struct MeshFrame : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit MeshFrame(size_t triangles)
        : target({1920, 1080}), mesh(device(), torus(triangles), "bench/torus"), renderer(target.layout), object(mesh) {
        object.setMaterial(&material);
        object.setRenderer(&renderer);
        target.camera.setPosition({0.0f, 0.6f, 2.4f});
        target.scene.setObjects({&object});
    }

    static MeshData torus(size_t triangles) {
        const auto sides = uint32_t(std::max(3.0, std::round(std::sqrt(double(triangles) / 2.0))));
        return MeshShapes::torus(0.8f, 0.3f, sides, sides);
    }

    Target target;
    GpuMesh mesh;
    ShadedMesh renderer;
    Material material;
    MeshObject object;
};

}

BENCH_GROUP(Mesh) { bench.config.sizes = {10'000, 100'000, 1'000'000, 4'000'000}; }

BENCH_GROUPED(Mesh, Solid, MeshFrame, "lit torus of N triangles, 1920×1080") {
    bench.measure<MeshFrame>([](MeshFrame& frame, Trace& trace) { frame.target.draw(trace); });
}

BENCH_GROUPED(Mesh, Triangles, MeshFrame, "the same torus with its triangles over it") {
    bench.measure<MeshFrame>([](MeshFrame& frame, Trace& trace) {
        frame.object.style.triangles = true;
        frame.target.draw(trace);
    });
}

BENCH_GROUPED(Mesh, HiddenVisible, MeshFrame, "the same torus, visible and dashed hidden lines") {
    bench.measure<MeshFrame>([](MeshFrame& frame, Trace& trace) {
        frame.object.style.surface = "flat";
        frame.object.style.edges = true;
        frame.object.style.edgeMode = "hidden-dashed";
        frame.target.draw(trace);
    });
}

BENCH_GROUPED(Mesh, Transparent, MeshFrame, "the same torus at half opacity, both sides") {
    bench.measure<MeshFrame>([](MeshFrame& frame, Trace& trace) {
        frame.material.opacity = 0.5f;
        frame.object.style.cullBack = false;
        frame.target.draw(trace);
    });
}

namespace {

Boundaries::Shape analyticContainer() {
    using Boundaries::Shape;
    return Shape::box(glm::vec3(5)).rounded(0.5f) | Shape::capsule({0, -7.5f, 0}, {0, 7.5f, 0}, 4);
}

struct ContainerMesh : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit ContainerMesh(size_t resolution, bool analytic = false)
        : target({1920, 1080}), mesh(device()), mesher(nullptr, mesh, uint32_t(resolution)), renderer(target.layout),
          object(mesh) {
        object.setRenderer(&renderer);
        if (analytic) {
            const auto shape = analyticContainer();
            mesher.set(Boundaries::Cpu::Domain::spaceOf(shape), shape.compile());
        } else
            mesher.set(Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)), container());
        mesher.build();
        target.scene.setObjects({&object});
    }

    Target target;
    GpuMesh mesh;
    BoundaryMesher mesher;
    ShadedMesh renderer;
    MeshObject object;
};

// The user's formula: rounded(cube(10), 0.5) + capsule(4, 15), with the same Space as the simulation.
struct AnalyticContainerMesh : ContainerMesh {
    explicit AnalyticContainerMesh(size_t resolution) : ContainerMesh(resolution, true) {
        const glm::vec3 camera{14, 9, 24};
        target.camera.setPosition(camera);
        target.camera.setRotation(glm::quat_cast(glm::inverse(glm::lookAt(camera, glm::vec3(0), glm::vec3(0, 1, 0)))));
        object.style.surface = "none";
        object.style.cullBack = false;
    }
    void drawFrame(const char* mode, Trace& trace) {
        object.style.edges = true;
        object.style.edgeMode = mode;
        target.draw(trace);
    }
};

}

BENCH_GROUP(BoundaryMesher) { bench.config.sizes = {64, 128, 256, 512}; }

BENCH_GROUPED(BoundaryMesher, Build, ContainerMesh, "boundary surface and geometric curves, relative accuracy N") {
    bench.measure<ContainerMesh>([](ContainerMesh& fixture, Trace& trace) {
        auto complete = trace.span(Phase::Complete);
        fixture.mesher.build();
    });
}

BENCH_GROUPED(BoundaryMesher, FrameNearWall, ContainerMesh,
              "the container mesh at 1920×1080, the camera next to the wall") {
    bench.measure<ContainerMesh>([](ContainerMesh& fixture, Trace& trace) {
        fixture.target.camera.setPosition({0.0f, 0.0f, 1.9f});
        fixture.target.draw(trace);
    });
}

BENCH_GROUP(BoundaryAnalytic) { bench.config.sizes = {128, 512}; }

BENCH_GROUPED(BoundaryAnalytic, Rebuild, AnalyticContainerMesh, "analytic cube/capsule union, relative accuracy N") {
    bench.measure<AnalyticContainerMesh>([](AnalyticContainerMesh& fixture, Trace& trace) {
        auto complete = trace.span(Phase::Complete);
        fixture.mesher.build();
    });
}

BENCH_GROUPED(BoundaryAnalytic, Visible, AnalyticContainerMesh, "geometric frame, visible lines, 1920x1080") {
    bench.measure<AnalyticContainerMesh>(
        [](AnalyticContainerMesh& fixture, Trace& trace) { fixture.drawFrame("visible", trace); });
}

BENCH_GROUPED(BoundaryAnalytic, HiddenDashed, AnalyticContainerMesh, "geometric frame, hidden dashed, 1920x1080") {
    bench.measure<AnalyticContainerMesh>(
        [](AnalyticContainerMesh& fixture, Trace& trace) { fixture.drawFrame("hidden-dashed", trace); });
}

BENCH_GROUPED(BoundaryAnalytic, HiddenSolid, AnalyticContainerMesh,
              "geometric frame, identical solid lines, 1920x1080") {
    bench.measure<AnalyticContainerMesh>(
        [](AnalyticContainerMesh& fixture, Trace& trace) { fixture.drawFrame("hidden-solid", trace); });
}

// [filter] [--filter <group|bench|mask>] [--tsv <file>] [--list]; a group run compares
// the implementations of each view.
int main(int argc, char** argv) {
    const int status = Lattice::Benchmarks::main(argc, argv);
    if (Wgpu::errorCount()) {
        std::cerr << "Graphics.bench: " << Wgpu::errorCount() << " GPU validation errors\n";
        return 1;
    }
    return status;
}
