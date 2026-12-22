#include "Kdk.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#else
#include <lattice-tools/Exception.hpp>
#endif

namespace Integrators::Cpu {

void kdkKickDriftScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                        Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                        const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                        const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;
    for (size_t a = 0; a < Data::Cpu::Field<Pos>::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), f = force.column(a);
        auto x1 = pos.column(a), v = vel.column(a);
        for (size_t i = begin; i < end; ++i) {
            const float vh = v[i] + f[i] * invM[i] * halfDt;
            v[i] = vh;
            x1[i] = x0[i] + vh * dt;
        }
    }
}

void kdkKickScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                   const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float halfDt = 0.5f * p.dt;
    for (size_t a = 0; a < Data::Cpu::Field<Vel>::ColumnCount; ++a) {
        auto v = vel.column(a);
        const auto f = force.column(a);
        for (size_t i = begin; i < end; ++i) v[i] += f[i] * invM[i] * halfDt;
    }
}

#if defined(__x86_64__) || defined(_M_X64)
COMPUTE_TARGET_AVX2 void kdkKickDriftAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                                          Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                                          const Data::Cpu::Field<Force>& force,
                                          const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float dt = p.dt, halfDt = 0.5f * dt;
    const __m256 vDt = _mm256_set1_ps(dt), vHalf = _mm256_set1_ps(halfDt);
    for (size_t a = 0; a < Data::Cpu::Field<Pos>::ColumnCount; ++a) {
        const float* x0 = prevPos.column(a).data();
        const float* f = force.column(a).data();
        float* x1 = pos.column(a).data();
        float* v = vel.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 a_i = _mm256_mul_ps(_mm256_loadu_ps(f + i), _mm256_loadu_ps(invM + i));
            const __m256 vh = _mm256_fmadd_ps(a_i, vHalf, _mm256_loadu_ps(v + i));
            _mm256_storeu_ps(v + i, vh);
            _mm256_storeu_ps(x1 + i, _mm256_fmadd_ps(vh, vDt, _mm256_loadu_ps(x0 + i)));
        }
        for (; i < end; ++i) {
            const float vh = v[i] + f[i] * invM[i] * halfDt;
            v[i] = vh;
            x1[i] = x0[i] + vh * dt;
        }
    }
}

COMPUTE_TARGET_AVX2 void kdkKickAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel,
                                     const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                                     const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float halfDt = 0.5f * p.dt;
    const __m256 vHalf = _mm256_set1_ps(halfDt);
    for (size_t a = 0; a < Data::Cpu::Field<Vel>::ColumnCount; ++a) {
        float* v = vel.column(a).data();
        const float* f = force.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 a_i = _mm256_mul_ps(_mm256_loadu_ps(f + i), _mm256_loadu_ps(invM + i));
            _mm256_storeu_ps(v + i, _mm256_fmadd_ps(a_i, vHalf, _mm256_loadu_ps(v + i)));
        }
        for (; i < end; ++i) v[i] += f[i] * invM[i] * halfDt;
    }
}
#else
void kdkKickDriftAvx2(Compute::CpuPass&, const Data::Cpu::Field<Pos>&, Compute::Write<Data::Cpu::Field<Pos>>,
                      Data::Cpu::Field<Vel>&, const Data::Cpu::Field<Force>&, const Data::Cpu::Field<InvMass>&,
                      const StepParams&) {
    throw Lattice::Exception<KdkKickDrift>("AVX2 implementation is unavailable on this architecture");
}

void kdkKickAvx2(Compute::CpuPass&, Data::Cpu::Field<Vel>&, const Data::Cpu::Field<Force>&,
                 const Data::Cpu::Field<InvMass>&, const StepParams&) {
    throw Lattice::Exception<KdkKick>("AVX2 implementation is unavailable on this architecture");
}
#endif

} // namespace Integrators::Cpu
