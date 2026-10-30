#include "Verlet.hpp"

#include <algorithm>

#include <Lattice/kernel/Compiler.hpp>

namespace Integrators {

void Verlet::predict() {
    // The forces of this step become the previous ones by exchanging the columns, not by
    // copying them; the other column is cleared for the forces of the next.
    particles->swapColumns<Force::X, PrevForceX>();
    particles->swapColumns<Force::Y, PrevForceY>();
    particles->swapColumns<Force::Z, PrevForceZ>();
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

    const float* RESTRICT pfx = particles->getCol<PrevForceX>();
    const float* RESTRICT pfy = particles->getCol<PrevForceY>();
    const float* RESTRICT pfz = particles->getCol<PrevForceZ>();

    const float* RESTRICT invMass = particles->getCol<InvMass>();
    const float dt = this->dt;

    // Mobile rows move with the forces of this step; every row's forces start from zero.
    team_->forRows(particles->size(), [=](size_t begin, size_t end) {
        const size_t mobile = std::min(end, n);
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { x[i] += (vx[i] + pfx[i] * invMass[i] * 0.5f * dt) * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { y[i] += (vy[i] + pfy[i] * invMass[i] * 0.5f * dt) * dt; }
#pragma GCC ivdep
        for (size_t i = begin; i < mobile; ++i) { z[i] += (vz[i] + pfz[i] * invMass[i] * 0.5f * dt) * dt; }
        std::fill(fx + begin, fx + end, 0.0f);
        std::fill(fy + begin, fy + end, 0.0f);
        std::fill(fz + begin, fz + end, 0.0f);
    });
}

void Verlet::correct() {
    float* RESTRICT vx = particles->getCol<Vel::X>();
    float* RESTRICT vy = particles->getCol<Vel::Y>();
    float* RESTRICT vz = particles->getCol<Vel::Z>();

    const float* RESTRICT fx = particles->getCol<Force::X>();
    const float* RESTRICT fy = particles->getCol<Force::Y>();
    const float* RESTRICT fz = particles->getCol<Force::Z>();

    const float* RESTRICT pfx = particles->getCol<PrevForceX>();
    const float* RESTRICT pfy = particles->getCol<PrevForceY>();
    const float* RESTRICT pfz = particles->getCol<PrevForceZ>();

    const float* RESTRICT invMass = particles->getCol<InvMass>();
    const float dt = this->dt;

    team_->forRows(particles->mobileCount(), [=](size_t begin, size_t end) {
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vx[i] += (pfx[i] + fx[i]) * (0.5f * dt * invMass[i]); }
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vy[i] += (pfy[i] + fy[i]) * (0.5f * dt * invMass[i]); }
#pragma GCC ivdep
        for (size_t i = begin; i < end; ++i) { vz[i] += (pfz[i] + fz[i]) * (0.5f * dt * invMass[i]); }
    });
}
}
