#include "KDK.hpp"

#include <algorithm>

#include <Lattice/kernel/Restrict.hpp>

namespace Integrators {

void KDK::kick() {
    float* RESTRICT vx = particles->getCol<Vel::X>();
    float* RESTRICT vy = particles->getCol<Vel::Y>();
    float* RESTRICT vz = particles->getCol<Vel::Z>();

    const float* RESTRICT fx = particles->getCol<Force::X>();
    const float* RESTRICT fy = particles->getCol<Force::Y>();
    const float* RESTRICT fz = particles->getCol<Force::Z>();

    const float* RESTRICT invMass = particles->getCol<InvMass>();
    const float dt = this->dt;

    team_->forRows(particles->mobileCount(), [=](size_t begin, size_t end) {
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vx[i] += fx[i] * invMass[i] * 0.5f * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vy[i] += fy[i] * invMass[i] * 0.5f * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vz[i] += fz[i] * invMass[i] * 0.5f * dt; }
    });
}

void KDK::drift() {
    const size_t n = particles->mobileCount();

    float* RESTRICT x = particles->getCol<Pos::X>();
    float* RESTRICT y = particles->getCol<Pos::Y>();
    float* RESTRICT z = particles->getCol<Pos::Z>();

    const float* RESTRICT vx = particles->getCol<Vel::X>();
    const float* RESTRICT vy = particles->getCol<Vel::Y>();
    const float* RESTRICT vz = particles->getCol<Vel::Z>();

    float* RESTRICT fx = particles->getCol<Force::X>();
    float* RESTRICT fy = particles->getCol<Force::Y>();
    float* RESTRICT fz = particles->getCol<Force::Z>();
    const float dt = this->dt;

    // Mobile rows move; the forces of every row are cleared for the rest of the step.
    team_->forRows(particles->size(), [=](size_t begin, size_t end) {
        const size_t mobile = std::min(end, n);
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { x[i] += vx[i] * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { y[i] += vy[i] * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { z[i] += vz[i] * dt; }
        std::fill(fx + begin, fx + end, 0.0f);
        std::fill(fy + begin, fy + end, 0.0f);
        std::fill(fz + begin, fz + end, 0.0f);
    });
}
}
