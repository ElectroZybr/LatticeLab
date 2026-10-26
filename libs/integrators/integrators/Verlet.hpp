#pragma once

#include <Lattice/kernel/PipelineAPI.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleStorage.hpp>

namespace Integrators {

/// Velocity Verlet: predict() moves the mobile particles and keeps their forces as the
/// previous ones, then clears them; the rest of the step (boundaries, forces) runs; correct()
/// updates the velocities with the mean of the old and new forces.
class Verlet final : public ParticleDynamics::IntegratorAPI {
public:
    // clang-format off
    struct PrevForceX { using type = float; };
    struct PrevForceY { using type = float; };
    struct PrevForceZ { using type = float; };
    // clang-format on

    Verlet(ParticleDynamics::ParticleStorage& storage, Lattice::PipelineAPI& rest) : particles(&storage), rest_(&rest) {
        particles->addCol<PrevForceX>();
        particles->addCol<PrevForceY>();
        particles->addCol<PrevForceZ>();
    }

    Verlet(const Verlet&) = delete;
    Verlet& operator=(const Verlet&) = delete;

    float dt = 0.01f;

    void step() override {
        predict();
        rest_->run();
        correct();
    }

    void predict();
    void correct();

    ~Verlet() override {
        particles->removeCol<PrevForceX>();
        particles->removeCol<PrevForceY>();
        particles->removeCol<PrevForceZ>();
    }

private:
    ParticleDynamics::ParticleStorage* particles;
    Lattice::PipelineAPI* rest_;
};
}
