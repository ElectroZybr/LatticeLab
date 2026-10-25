#pragma once

#include <Lattice/kernel/PipelineAPI.hpp>

namespace ParticleDynamics {

/// A force of a step: run() adds its forces to the force columns at the current
/// positions. Walls, Lennard-Jones, Coulomb are force fields alike; the step runs them
/// in its `forces` group, in tree order.
struct ForceField : Lattice::PipelineAPI {};

}
