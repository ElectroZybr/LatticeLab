#pragma once

#include <string>

namespace Boundaries {

/// Which columns of a particle table (Data::SoA) the CPU walls read and write, by name.
/// Columns are f32. A stage uses only what it needs: Constrain — positions and
/// velocities, Force — positions and forces.
struct ParticleLayout {
    std::string x, y, z;
    std::string vx, vy, vz;
    std::string fx, fy, fz;
};

}
