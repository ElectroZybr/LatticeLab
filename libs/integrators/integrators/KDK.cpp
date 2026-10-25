#include "KDK.hpp"

#include <algorithm>

#include <Lattice/kernel/Restrict.hpp>


namespace Integrators {

void KDK::kick() {
    const size_t n = particles->mobileCount();

    float* RESTRICT vx = particles->getCol<Vel::X>();
    float* RESTRICT vy = particles->getCol<Vel::Y>();
    float* RESTRICT vz = particles->getCol<Vel::Z>();

    const float* RESTRICT fx = particles->getCol<Force::X>();
    const float* RESTRICT fy = particles->getCol<Force::Y>();
    const float* RESTRICT fz = particles->getCol<Force::Z>();

    const float* RESTRICT invMass = particles->getCol<InvMass>();

    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        vx[i] += fx[i] * invMass[i] * 0.5f * dt;
    }
    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        vy[i] += fy[i] * invMass[i] * 0.5f * dt;
    }
    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        vz[i] += fz[i] * invMass[i] * 0.5f * dt;
    }
}

void KDK::drift() {
    const size_t n = particles->mobileCount();

    float* RESTRICT x = particles->getCol<Pos::X>();
    float* RESTRICT y = particles->getCol<Pos::Y>();
    float* RESTRICT z = particles->getCol<Pos::Z>();

    const float* RESTRICT vx = particles->getCol<Vel::X>();
    const float* RESTRICT vy = particles->getCol<Vel::Y>();
    const float* RESTRICT vz = particles->getCol<Vel::Z>();

    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        x[i] += vx[i] * dt;
    }
    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        y[i] += vy[i] * dt;
    }
    #pragma GCC ivdep
    for (size_t i = 0; i < n; ++i) {
        z[i] += vz[i] * dt;
    }

    const size_t rows = particles->size();
    std::fill_n(particles->getCol<Force::X>(), rows, 0.0f);
    std::fill_n(particles->getCol<Force::Y>(), rows, 0.0f);
    std::fill_n(particles->getCol<Force::Z>(), rows, 0.0f);
}
}
