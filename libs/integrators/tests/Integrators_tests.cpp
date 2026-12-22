#include <lattice-test/Tests.hpp>
// The halves of a scheme around the forces of a step, run by the program of the step over
// fields of one part: no runtime in this executable.
#include <cmath>
#include <glm/vec3.hpp>
#include <integrators/Stages.hpp>
#include <parallelcpu/Executor.hpp>
#include <transfer-cpu/Domain.hpp>

using namespace ParticleDynamics;

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

/// The forces of the rest of the step on the cleared ones: F += constant − spring·x.
struct Forces final : Parallel::StageModelAPI, Parallel::Cpu::KernelAPI {
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Force>(), .writes = Parallel::fields<Force>()};
    }
    glm::vec3 at(glm::vec3 x) const { return constant - spring * x; }
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.read<Pos>();
        const auto force = io.read<Force>();
        const auto next = io.write<Force>();
        for (size_t i = begin; i < end; ++i) {
            const glm::vec3 f = at({pos.column<Pos::X>()[i], pos.column<Pos::Y>()[i], pos.column<Pos::Z>()[i]});
            next.column<Force::X>()[i] = force.column<Force::X>()[i] + f.x;
            next.column<Force::Y>()[i] = force.column<Force::Y>()[i] + f.y;
            next.column<Force::Z>()[i] = force.column<Force::Z>()[i] + f.z;
        }
    }
    glm::vec3 constant{0.0f};
    float spring = 0.0f;
};

/// Particles of one part, the first `mobile` of them moving; a step is the first half, the
/// forces, the second half.
template<class First, class FirstCpu, class Second, class SecondCpu>
struct World {
    World(std::vector<glm::vec3> pos, std::vector<glm::vec3> vel, float invMass, size_t mobile)
        : particles({.parts = 1, .capacity = 4}) {
        Data::Table& parts = particles.parts();
        parts.add<Pos>(), parts.add<Vel>(), parts.add<Force>({.buffers = 3}), parts.add<InvMass>();
        particles.setRows(0, pos.size(), mobile);
        std::vector<glm::vec3> force;
        for (const auto x : pos) force.push_back(forces.at(x));
        publish<Pos>(pos), publish<Vel>(vel), publish<Force>(force);
        auto mass = parts.field<InvMass>(0).write(memory);
        std::ranges::fill(Data::Cpu::write<InvMass>(*mass, pos.size()).template column<InvMass>(), invMass);
        parts.field<InvMass>(0).publish(std::move(*mass));
        program.setStages({{&first, &firstCpu}, {&forces, &forces}, {&second, &secondCpu}});
    }
    /// Forces of the start of the step follow the forces of the stage.
    void start() {
        std::vector<glm::vec3> force;
        for (size_t i = 0; i < particles.rows(0); ++i) force.push_back(forces.at(get<Pos>(i)));
        publish<Force>(force);
    }
    template<class Field>
    void publish(const std::vector<glm::vec3>& rows) {
        auto& versions = particles.parts().template field<Field>(0);
        auto write = versions.write(memory);
        const auto view = Data::Cpu::write<Field>(*write, rows.size());
        for (size_t i = 0; i < rows.size(); ++i) {
            view.template column<typename Field::X>()[i] = rows[i].x;
            view.template column<typename Field::Y>()[i] = rows[i].y;
            view.template column<typename Field::Z>()[i] = rows[i].z;
        }
        versions.publish(std::move(*write));
    }
    template<class Field>
    glm::vec3 get(size_t row) {
        const auto lease = particles.parts().template field<Field>(0).source().latest()->read();
        const auto view = Data::Cpu::read<Field>(lease, particles.rows(0));
        return {view.template column<typename Field::X>()[row], view.template column<typename Field::Y>()[row],
                view.template column<typename Field::Z>()[row]};
    }

    Inline executor;
    Transfer::Cpu::Domain memory{{1}, executor};
    Particles particles;
    // Every row may get a thread of its own: the kernels run split even on a few particles.
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 0, 1};
    float dt = 0.01f;
    First first{dt};
    FirstCpu firstCpu{first, particles};
    Forces forces;
    Second second{dt};
    SecondCpu secondCpu{second, particles};
    Parallel::Cpu::Executor program{particles.parts(), memory, team};
};

using Verlet = World<Integrators::VerletPredict, Integrators::Cpu::VerletPredict, Integrators::VerletCorrect,
                     Integrators::Cpu::VerletCorrect>;
using Kdk =
    World<Integrators::KdkKickDrift, Integrators::Cpu::KdkKickDrift, Integrators::KdkKick, Integrators::Cpu::KdkKick>;

}

TEST(Integrators_verletMovesMobileParticles, Lattice::Fixture) {
    Verlet world{{{0, 0, 0}, {5, 5, 5}}, {{1, 2, 0}, {1, 1, 1}}, 1.0f, 1};
    world.dt = 0.5f;
    world.program.run();
    const auto position = world.get<Pos>(0);
    REQUIRE((std::abs(position.x - 0.5f) < 1e-6f && std::abs(position.y - 1.0f) < 1e-6f), "mobile particle moved");
    REQUIRE((world.get<Pos>(1).x == 5.0f && world.get<Vel>(1).x == 1.0f), "fixed particle stays");
}

/// Under a constant force the position follows x = v·t + ½(F/m)·t² exactly.
template<class Scheme>
void followsConstantForce() {
    Scheme world{{{0, 0, 0}, {5, 5, 5}}, {{1, 0, 0}, {1, 1, 1}}, 0.5f, 1};
    world.forces.constant = {0, 4, 0};
    world.start();
    world.dt = 0.1f;
    for (int step = 0; step < 50; ++step) world.program.run();
    const float t = 5.0f;
    const auto position = world.template get<Pos>(0);
    const auto velocity = world.template get<Vel>(0);
    REQUIRE((std::abs(position.x - t) < 1e-4f && std::abs(position.y - 0.5f * 2.0f * t * t) < 1e-3f),
            "position under a constant force");
    REQUIRE((std::abs(velocity.y - 2.0f * t) < 1e-4f), "velocity under a constant force");
    REQUIRE((world.template get<Pos>(1).x == 5.0f), "fixed particle stays");
}

TEST(Integrators_verletFollowsConstantForce, Lattice::Fixture) { followsConstantForce<Verlet>(); }
TEST(Integrators_kdkFollowsConstantForce, Lattice::Fixture) { followsConstantForce<Kdk>(); }

/// KDK and velocity Verlet are the same scheme: on a spring they give the same trajectory.
TEST(Integrators_kdkMatchesVerletOnSpring, Lattice::Fixture) {
    const auto run = []<class Scheme>(Scheme&& world) {
        world.forces.spring = 1.0f;
        world.start();
        world.dt = 0.05f;
        for (int step = 0; step < 400; ++step) world.program.run();
        return std::pair{world.template get<Pos>(0).x, world.template get<Vel>(0).x};
    };
    const auto kdk = run(Kdk{{{1, 0, 0}}, {{0, 0, 0}}, 1.0f, 1});
    const auto verlet = run(Verlet{{{1, 0, 0}}, {{0, 0, 0}}, 1.0f, 1});
    REQUIRE((std::abs(kdk.first - verlet.first) < 1e-4f && std::abs(kdk.second - verlet.second) < 1e-4f),
            "same trajectory");
    const float energy = 0.5f * (kdk.first * kdk.first + kdk.second * kdk.second);
    REQUIRE((std::abs(energy - 0.5f) < 1e-2f), "energy of the spring is kept");
}
