#include "KDK.hpp"

#include <algorithm>

#include <Lattice/kernel/Compiler.hpp>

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

void KDK::kickDrift() {
    const size_t n = particles->mobileCount();

    float* RESTRICT x = particles->getCol<Pos::X>();
    float* RESTRICT y = particles->getCol<Pos::Y>();
    float* RESTRICT z = particles->getCol<Pos::Z>();

    float* RESTRICT vx = particles->getCol<Vel::X>();
    float* RESTRICT vy = particles->getCol<Vel::Y>();
    float* RESTRICT vz = particles->getCol<Vel::Z>();

    float* RESTRICT fx = particles->getCol<Force::X>();
    float* RESTRICT fy = particles->getCol<Force::Y>();
    float* RESTRICT fz = particles->getCol<Force::Z>();

    const float* RESTRICT invMass = particles->getCol<InvMass>();
    const float dt = this->dt;

    team_->forRows(particles->size(), [=](size_t begin, size_t end) {
        const size_t mobile = std::min(end, n);
        // One axis per loop: few streams of stores per loop.
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) {
            vx[i] += fx[i] * invMass[i] * 0.5f * dt;
            x[i] += vx[i] * dt;
        }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) {
            vy[i] += fy[i] * invMass[i] * 0.5f * dt;
            y[i] += vy[i] * dt;
        }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) {
            vz[i] += fz[i] * invMass[i] * 0.5f * dt;
            z[i] += vz[i] * dt;
        }
        std::fill(fx + begin, fx + end, 0.0f);
        std::fill(fy + begin, fy + end, 0.0f);
        std::fill(fz + begin, fz + end, 0.0f);
    });
}
}
