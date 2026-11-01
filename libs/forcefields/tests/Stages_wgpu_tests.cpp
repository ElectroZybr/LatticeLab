#include <lattice-test/Tests.hpp>
#include <chrono>
#include <cmath>
#include <deque>
#include <forcefieldswgpu/Stages.hpp>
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

}

// Pairs on the GPU — one dispatch per part of positions — equal the CPU sum over both parts.
TEST(ForceFields_pairs_on_the_gpu_match_the_cpu, Lattice::Fixture) {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    try {
        device = std::make_unique<::Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    const auto errors = ::Wgpu::errorCount();
    {
        Inline executor;
        Transfer::Cpu::Domain host{{1}, executor};
        Transfer::Wgpu::Domain gpu{{2}, *device, executor};
        Particles particles{{.parts = 2, .capacity = 64}};
        particles.setRows(0, 60, 60);
        particles.setRows(1, 40, 30);
        particles.parts().add<Pos>({.buffers = 4});
        particles.parts().add<Force>({.buffers = 4});
        const auto until = [&](auto ready) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!ready() && std::chrono::steady_clock::now() < deadline) {
                gpu.serve();
                std::this_thread::yield();
            }
            REQUIRE((ready()), "GPU work completed");
        };
        std::deque<Transfer::ReadLease> held;
        const auto on = [&]<class Field>(size_t part, const Transfer::Snapshot& version,
                                         Transfer::DomainAPI& domain) -> const Transfer::ReadLease& {
            const auto delivery = particles.parts().field<Field>(part).read(version, domain);
            until([&] { return delivery.completion().status() != Transfer::Completion::Status::Pending; });
            delivery.completion().requireReady();
            return held.emplace_back(delivery.read());
        };
        // A jittered grid with a spacing near σ: every row has neighbours within the cutoff.
        std::optional<Transfer::Snapshot> pos[2], force[2];
        for (size_t part = 0, row = 0; part < 2; ++part) {
            auto write = particles.parts().field<Pos>(part).write(host);
            const auto p = Data::Cpu::write<Pos>(*write, particles.rows(part));
            auto forceWrite = particles.parts().field<Force>(part).write(host);
            const auto f = Data::Cpu::write<Force>(*forceWrite, particles.rows(part));
            for (size_t i = 0; i < p.rows(); ++i, ++row) {
                p.column<Pos::X>()[i] = 0.25f * float(row % 5) + 0.01f * std::sin(float(row));
                p.column<Pos::Y>()[i] = 0.25f * float(row / 5 % 5) + 0.01f * std::cos(float(row));
                p.column<Pos::Z>()[i] = 0.25f * float(row / 25);
                f.column<Force::X>()[i] = 0.1f, f.column<Force::Y>()[i] = -0.2f, f.column<Force::Z>()[i] = 0.3f;
            }
            pos[part] = particles.parts().field<Pos>(part).publish(std::move(*write));
            force[part] = particles.parts().field<Force>(part).publish(std::move(*forceWrite));
        }
        const Boundaries::Space space{glm::vec3(0.0f), glm::vec3(1.25f), glm::bvec3(true, false, false)};
        ForceFields::Pairs model{space};
        ForceFields::Cpu::Pairs onCpu{model, particles};
        ForceFields::Wgpu::Pairs onGpu{model, particles, *device};
        static Tasks::Pool pool{2};
        for (size_t part = 0; part < 2; ++part) {
            const auto rows = particles.rows(part);
            Parallel::Cpu::PartIo cpu{part, rows};
            Parallel::Wgpu::PartIo onDevice{part, rows};
            for (size_t other = 0; other < 2; ++other) {
                cpu.input<Pos>(other, on.operator()<Pos>(other, *pos[other], host), particles.rows(other));
                onDevice.input<Pos>(other, on.operator()<Pos>(other, *pos[other], gpu), particles.rows(other));
            }
            cpu.input<Force>(part, on.operator()<Force>(part, *force[part], host), rows);
            onDevice.input<Force>(part, on.operator()<Force>(part, *force[part], gpu), rows);
            auto cpuOut = particles.parts().field<Force>(part).write(host);
            auto gpuOut = particles.parts().field<Force>(part).write(gpu);
            cpu.output<Force>(*cpuOut);
            onDevice.output<Force>(*gpuOut);
            Parallel::Cpu::run(Tasks::Team{pool, 1, 1}, onCpu, cpu);
            ::Wgpu::CommandList commands{*device};
            onGpu.record(commands, onDevice);
            commands.submit();
            auto produced = std::make_shared<Transfer::CompletionSource>();
            device->onSubmittedWorkDone([produced](std::exception_ptr error) {
                if (error)
                    produced->fail(error);
                else
                    produced->succeed();
            });
            const auto version =
                particles.parts().field<Force>(part).publish(std::move(*gpuOut), produced->completion());
            const auto back = Data::Cpu::read<Force>(on.operator()<Force>(part, version, host), rows);
            const auto expected = Data::Cpu::write<Force>(*cpuOut, rows);
            const auto close = [](std::span<const float> a, std::span<float> b) {
                return std::ranges::equal(
                    a, b, [](float x, float y) { return std::abs(x - y) <= 1e-3f + 1e-4f * std::abs(y); });
            };
            REQUIRE((close(back.column<Force::X>(), expected.column<Force::X>()) &&
                     close(back.column<Force::Y>(), expected.column<Force::Y>()) &&
                     close(back.column<Force::Z>(), expected.column<Force::Z>())),
                    "GPU forces equal the CPU forces");
            REQUIRE((std::abs(expected.column<Force::X>()[0] - 0.1f) > 1e-3f), "the pairs pushed");
        }
        held.clear();
        particles.parts().close();
        while (!particles.parts().idle()) gpu.serve();
        gpu.close();
        host.close();
        while (gpu.drain().status() == Transfer::Completion::Status::Pending) gpu.serve();
    }
    REQUIRE((::Wgpu::errorCount() == errors && device->resources().size() == 0), "no validation errors or leaks");
}
