#pragma once

#include <Lattice/kernel/PipelineAPI.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

namespace Integrators {

/// Kick-drift-kick (leapfrog): half a kick with the old forces, a drift with the half-step
/// velocities, the rest of the step (boundaries, forces) on cleared forces, half a kick with
/// the new ones. Same trajectory as velocity Verlet, without columns of previous forces. The
/// kicks and the drift split the rows over `team`.
class KDK final : public ParticleDynamics::IntegratorAPI {
public:
    KDK(ParticleDynamics::ParticleStorage& storage, Lattice::PipelineAPI& rest, const Tasks::Team& team)
        : particles(&storage), rest_(&rest), team_(&team) {}

    KDK(const KDK&) = delete;
    KDK& operator=(const KDK&) = delete;

    float dt = 0.01f;

    void step() override {
        kickDrift();
        rest_->run();
        kick();
    }

    /// Mobile velocities += ½·dt·F/m.
    void kick();
    /// A kick, then mobile positions += dt·v, then all forces are cleared for the rest of the
    /// step: one pass over the rows.
    void kickDrift();

private:
    ParticleDynamics::ParticleStorage* particles;
    Lattice::PipelineAPI* rest_;
    const Tasks::Team* team_;
};
}
