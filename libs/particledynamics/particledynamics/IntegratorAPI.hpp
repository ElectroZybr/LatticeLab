#pragma once

namespace ParticleDynamics {

/// The scheme of a simulation step: when to move the particles, when to run the rest of
/// the step (boundaries, forces) and when to update the velocities. Verlet, KDK and
/// thermostats differ only here, so swapping the scheme leaves the step pipeline alone.
struct IntegratorAPI {
    virtual ~IntegratorAPI() = default;
    virtual void step() = 0;
};

}
