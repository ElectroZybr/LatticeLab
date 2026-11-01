#pragma once

#include <Lattice/kernel/PipelineAPI.hpp>

namespace ParticleDynamics {

/// The scheme of a simulation step, as a stage of it: when to move the particles, when to
/// run the rest of the step (boundaries, forces) and when to update the velocities. Verlet,
/// KDK and thermostats differ only here, so swapping the scheme leaves the rest alone.
struct IntegratorAPI : Lattice::PipelineAPI {};

}
