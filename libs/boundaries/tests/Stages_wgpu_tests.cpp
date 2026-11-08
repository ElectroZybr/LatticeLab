#include <lattice-test/Tests.hpp>
#include <boundaries/Shape.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundarieswgpu/Stages.hpp>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <random>
#include <thread>
#include <transfercpu/Domain.hpp>
#include <transferwgpu/Domain.hpp>

using namespace ParticleDynamics;

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

/// One part of 100 rows, the last 10 fixed, on the CPU and on the GPU.
struct Bench {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    Inline executor;
    std::unique_ptr<Transfer::Cpu::Domain> host;
    std::unique_ptr<Transfer::Wgpu::Domain> gpu;
    Particles particles{{.parts = 1, .capacity = 100}};
    std::deque<Transfer::ReadLease> held;

    Bench() {
        try {
            device = std::make_unique<::Wgpu::Device>(instance);
        } catch (const std::exception& error) { SKIP(error.what()); }
        host = std::make_unique<Transfer::Cpu::Domain>(Transfer::DomainId{1}, executor);
        gpu = std::make_unique<Transfer::Wgpu::Domain>(Transfer::DomainId{2}, *device, executor);
        particles.setRows(0, 100, 90);
        auto& parts = particles.parts();
        parts.add<Pos>({.buffers = 8});
        parts.add<Vel>({.buffers = 8});
        parts.add<Force>({.buffers = 8});
    }
    ~Bench() {
        if (!device) return;
        held.clear();
        particles.parts().close();
        while (!particles.parts().idle()) gpu->serve();
        gpu->close();
        host->close();
        while (gpu->drain().status() == Transfer::Completion::Status::Pending) gpu->serve();
    }
    template<class Ready>
    void until(Ready ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!ready() && std::chrono::steady_clock::now() < deadline) {
            gpu->serve();
            std::this_thread::yield();
        }
        REQUIRE((ready()), "GPU work completed");
    }
    template<class Field>
    Transfer::Snapshot random(uint32_t seed) {
        std::mt19937 generator(seed);
        std::uniform_real_distribution<float> unit(0.1f, 1.0f);
        auto& versions = particles.parts().field<Field>(0);
        auto write = versions.write(*host);
        for (auto& value : std::span(reinterpret_cast<float*>(Transfer::Cpu::map(*write).data()),
                                     Transfer::Cpu::map(*write).size() / sizeof(float)))
            value = unit(generator);
        return versions.publish(std::move(*write));
    }
    template<class Field>
    const Transfer::ReadLease& on(Transfer::DomainAPI& domain, const Transfer::Snapshot& version) {
        const auto delivery = particles.parts().field<Field>(0).read(version, domain);
        until([&] { return delivery.completion().status() != Transfer::Completion::Status::Pending; });
        delivery.completion().requireReady();
        return held.emplace_back(delivery.read());
    }
};

/// A half on the CPU and on the GPU over the same versions: the GPU result, brought back to
/// the CPU through the versions, equals the CPU one within float rounding.
template<class Model, class CpuKernel, class GpuKernel, class... Written>
void compare(Bench& bench, Model& model, std::function<void(Parallel::Cpu::PartIo&, Parallel::Wgpu::PartIo&)> inputs) {
    model.prepare();
    CpuKernel onCpu{model, bench.particles};
    GpuKernel onGpu{model, bench.particles, *bench.device};
    Parallel::Cpu::PartIo cpu{0, 100};
    Parallel::Wgpu::PartIo gpu{0, 100};
    inputs(cpu, gpu);
    std::array<std::optional<Transfer::WriteLease>, sizeof...(Written)> cpuOut{
        bench.particles.parts().field<Written>(0).write(*bench.host)...};
    std::array<std::optional<Transfer::WriteLease>, sizeof...(Written)> gpuOut{
        bench.particles.parts().field<Written>(0).write(*bench.gpu)...};
    size_t at = 0;
    ((cpu.template output<Written>(*cpuOut[at]), gpu.template output<Written>(*gpuOut[at]), ++at), ...);
    static Tasks::Pool pool{2};
    Parallel::Cpu::run(Tasks::Team{pool, 1, 1}, onCpu, cpu);
    ::Wgpu::CommandList commands{*bench.device};
    onGpu.record(commands, gpu);
    commands.submit();
    auto produced = std::make_shared<Transfer::CompletionSource>();
    bench.device->onSubmittedWorkDone([produced](std::exception_ptr error) {
        if (error)
            produced->fail(error);
        else
            produced->succeed();
    });
    at = 0;
    const auto check = [&]<class Field>(size_t index) {
        const auto version =
            bench.particles.parts().field<Field>(0).publish(std::move(*gpuOut[index]), produced->completion());
        const auto back = Data::Cpu::read<Field>(bench.on<Field>(*bench.host, version), 100);
        const auto expected = Data::Cpu::write<Field>(*cpuOut[index], 100);
        bool close = true;
        [&]<class... C>(std::tuple<C...>*) {
            ((close = close && std::ranges::equal(
                                   back.template column<C>(), expected.template column<C>(),
                                   [](float a, float b) { return std::abs(a - b) <= 1e-5f + 1e-4f * std::abs(b); })),
             ...);
        }(static_cast<typename Data::Field<Field>::Columns*>(nullptr));
        return close;
    };
    bool all = true;
    ((all = all && check.template operator()<Written>(at++)), ...);
    REQUIRE((all), "the GPU stage equals the CPU stage");
}

}

// Wrap and both walls on the GPU over the same versions as on the CPU: equal within rounding;
// positions spread over the wall of a sphere and past the periodic side of the box.
TEST(Boundaries_stages_on_the_gpu_match_the_cpu, Lattice::Fixture) {
    Bench bench;
    const auto errors = ::Wgpu::errorCount();
    auto& positions = bench.particles.parts().field<Pos>(0);
    auto write = positions.write(*bench.host);
    const auto view = Data::Cpu::write<Pos>(*write, 100);
    for (size_t i = 0; i < 100; ++i) {
        const float t = float(i) * 0.37f;
        view.column<Pos::X>()[i] = 1.7f * std::cos(t) + (i % 5 == 0 ? 2.6f : 0.0f);
        view.column<Pos::Y>()[i] = 1.6f * std::sin(t);
        view.column<Pos::Z>()[i] = 0.2f * std::sin(3.0f * t);
    }
    const auto pos = positions.publish(std::move(*write));
    const auto vel = bench.random<Vel>(2), force = bench.random<Force>(3);
    auto& host = *bench.host;
    auto& gpu = *bench.gpu;
    Boundaries::Cpu::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f), glm::bvec3(true, false, false)),
                                   Boundaries::Shape::sphere(1.5f)};
    Boundaries::Cpu::WallLaws laws{domain};
    Boundaries::Wrap wrap{domain.space()};
    compare<Boundaries::Wrap, Boundaries::Cpu::Wrap, Boundaries::Wgpu::Wrap, Pos>(
        bench, wrap, [&](Parallel::Cpu::PartIo& c, Parallel::Wgpu::PartIo& g) {
            c.input<Pos>(0, bench.on<Pos>(host, pos), 100), g.input<Pos>(0, bench.on<Pos>(gpu, pos), 100);
        });
    REQUIRE((laws.setLaw("hard").has_value()));
    laws.setRestitution(0.5f);
    Boundaries::WallConstraint constraint{laws};
    compare<Boundaries::WallConstraint, Boundaries::Cpu::WallConstraint, Boundaries::Wgpu::WallConstraint, Pos, Vel>(
        bench, constraint, [&](Parallel::Cpu::PartIo& c, Parallel::Wgpu::PartIo& g) {
            c.input<Pos>(0, bench.on<Pos>(host, pos), 100), g.input<Pos>(0, bench.on<Pos>(gpu, pos), 100);
            c.input<Vel>(0, bench.on<Vel>(host, vel), 100), g.input<Vel>(0, bench.on<Vel>(gpu, vel), 100);
        });
    REQUIRE((laws.setLaw("soft").has_value()));
    Boundaries::WallForce soft{laws};
    compare<Boundaries::WallForce, Boundaries::Cpu::WallForce, Boundaries::Wgpu::WallForce, Force>(
        bench, soft, [&](Parallel::Cpu::PartIo& c, Parallel::Wgpu::PartIo& g) {
            c.input<Pos>(0, bench.on<Pos>(host, pos), 100), g.input<Pos>(0, bench.on<Pos>(gpu, pos), 100);
            c.input<Force>(0, bench.on<Force>(host, force), 100), g.input<Force>(0, bench.on<Force>(gpu, force), 100);
        });
    REQUIRE((::Wgpu::errorCount() == errors), "no validation errors");
}
