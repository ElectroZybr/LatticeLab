#include <lattice-test/Tests.hpp>
// Plain integrators over plain storage: no runtime in this executable.
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <utility>
#include <stdexcept>
#include <integrators/KDK.hpp>
#include <tasks/Team.hpp>
#include <integrators/Verlet.hpp>

using namespace ParticleDynamics;

namespace {
/// Every row may get a thread of its own: the kernels run split even on a few particles.
const Tasks::Team& team() {
    static Tasks::Pool pool{4};
    static const Tasks::Team team{pool, 0, 1};
    return team;
}

/// The rest of a step, as a pipeline would run it between the integrator's halves.
struct Rest final : Lattice::PipelineAPI {
    std::function<void()> work;
    int runs = 0;
    void run() override {
        ++runs;
        if (work) work();
    }
};

TEST(Integrators_verletMovesMobileParticles, Lattice::Fixture) {
    ParticleStorage storage;
    storage.add({0, 0, 0}, {1, 2, 0});
    storage.add({5, 5, 5}, {1, 1, 1}, true);
    storage.at<InvMass>(0) = 1.0f;
    {
        Rest rest;
        Integrators::Verlet verlet{storage, rest, team()};
        verlet.dt = 0.5f;
        REQUIRE((storage.has("PrevForceX")), "Verlet adds its columns");
        verlet.step();
        REQUIRE((rest.runs == 1), "the rest of the step runs once, between the halves");
        const auto position = storage.get<Pos>(0);
        REQUIRE((std::abs(position.x - 0.5f) < 1e-6f && std::abs(position.y - 1.0f) < 1e-6f), "mobile particle moved");
        REQUIRE((storage.get<Pos>(1).x == 5.0f), "fixed particle stays");
    }
    REQUIRE((!storage.has("PrevForceX")), "Verlet removes its columns");
}

/// Under a constant force the position follows x = v·t + ½(F/m)·t² exactly.
TEST(Integrators_verletFollowsConstantForce, Lattice::Fixture) {
    ParticleStorage storage;
    storage.add({0, 0, 0}, {1, 0, 0});
    storage.at<InvMass>(0) = 0.5f;
    Rest rest;
    Integrators::Verlet verlet{storage, rest, team()};
    verlet.dt = 0.1f;
    const auto force = [&] { storage.at<Force::Y>(0) += 4.0f; };
    rest.work = force;
    force();
    for (int step = 0; step < 50; ++step) verlet.step();
    const float t = 5.0f;
    const auto position = storage.get<Pos>(0);
    const auto velocity = storage.get<Vel>(0);
    REQUIRE((std::abs(position.x - t) < 1e-4f && std::abs(position.y - 0.5f * 2.0f * t * t) < 1e-3f),
            "position under a constant force");
    REQUIRE((std::abs(velocity.y - 2.0f * t) < 1e-4f), "velocity under a constant force");
}

TEST(Integrators_kdkFollowsConstantForce, Lattice::Fixture) {
    ParticleStorage storage;
    storage.add({0, 0, 0}, {1, 0, 0});
    storage.add({5, 5, 5}, {1, 1, 1}, true);
    storage.at<InvMass>(0) = 0.5f;
    Rest rest;
    Integrators::KDK kdk{storage, rest, team()};
    kdk.dt = 0.1f;
    const auto force = [&] { storage.at<Force::Y>(0) += 4.0f; };
    rest.work = force;
    force();
    for (int step = 0; step < 50; ++step) kdk.step();
    const float t = 5.0f;
    const auto position = storage.get<Pos>(0);
    const auto velocity = storage.get<Vel>(0);
    REQUIRE((rest.runs == 50), "the rest of the step runs once per step");
    REQUIRE((std::abs(position.x - t) < 1e-4f && std::abs(position.y - 0.5f * 2.0f * t * t) < 1e-3f),
            "position under a constant force");
    REQUIRE((std::abs(velocity.y - 2.0f * t) < 1e-4f), "velocity under a constant force");
    REQUIRE((storage.get<Pos>(1).x == 5.0f), "fixed particle stays");
}

/// KDK and velocity Verlet are the same scheme: on a spring they give the same trajectory.
TEST(Integrators_kdkMatchesVerletOnSpring, Lattice::Fixture) {
    auto run = [](auto make) {
        ParticleStorage storage;
        storage.add({1, 0, 0}, {0, 0, 0});
        storage.at<InvMass>(0) = 1.0f;
        Rest rest;
        rest.work = [&] { storage.at<Force::X>(0) = -storage.get<Pos>(0).x; };
        rest.work();
        auto integrator = make(storage, rest);
        integrator->dt = 0.05f;
        for (int step = 0; step < 400; ++step) integrator->step();
        return std::pair{storage.get<Pos>(0).x, storage.get<Vel>(0).x};
    };
    const auto kdk = run([](auto& s, auto& r) { return std::make_unique<Integrators::KDK>(s, r, team()); });
    const auto verlet = run([](auto& s, auto& r) { return std::make_unique<Integrators::Verlet>(s, r, team()); });
    REQUIRE((std::abs(kdk.first - verlet.first) < 1e-4f && std::abs(kdk.second - verlet.second) < 1e-4f),
            "same trajectory");
    const float energy = 0.5f * (kdk.first * kdk.first + kdk.second * kdk.second);
    REQUIRE((std::abs(energy - 0.5f) < 1e-2f), "energy of the spring is kept");
}
}
