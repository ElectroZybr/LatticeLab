#pragma once

#include <Lattice/kernel/PipelineAPI.hpp>

namespace ParticleDynamics {

/// What happens to particles at the boundaries once they moved: run() corrects their
/// positions and velocities (wrap along periodic axes, out of hard walls). The step runs
/// them in its `boundary` group, before the forces.
struct BoundaryCondition : Lattice::PipelineAPI {};

}
