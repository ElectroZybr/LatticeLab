#include "Verlet.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#else
#include <lattice-tools/Exception.hpp>
#endif

namespace Integrators::Cpu {

void verletPredictScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                         Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;
    for (size_t a = 0; a < Data::Cpu::Field<Pos>::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), v = vel.column(a), f = prevForce.column(a);
        auto x1 = pos.column(a);
        for (size_t i = begin; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

void verletCorrectScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float halfDt = 0.5f * p.dt;
    for (size_t a = 0; a < Data::Cpu::Field<Vel>::ColumnCount; ++a) {
        auto v = vel.column(a);
        const auto f = force.column(a), pf = prevForce.column(a);
        for (size_t i = begin; i < end; ++i) v[i] += (pf[i] + f[i]) * (halfDt * invM[i]);
    }
}

#if defined(__x86_64__) || defined(_M_X64)
COMPUTE_TARGET_AVX2 void verletPredictAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                                           Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                                           const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                                           const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float dt = p.dt, halfDt = 0.5f * dt;
    const __m256 vDt = _mm256_set1_ps(dt), vHalf = _mm256_set1_ps(halfDt);
    for (size_t a = 0; a < Data::Cpu::Field<Pos>::ColumnCount; ++a) {
        const float* x0 = prevPos.column(a).data();
        const float* v = vel.column(a).data();
        const float* f = prevForce.column(a).data();
        float* x1 = pos.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 a_i = _mm256_mul_ps(_mm256_loadu_ps(f + i), _mm256_loadu_ps(invM + i));
            const __m256 v_h = _mm256_fmadd_ps(a_i, vHalf, _mm256_loadu_ps(v + i));
            _mm256_storeu_ps(x1 + i, _mm256_fmadd_ps(v_h, vDt, _mm256_loadu_ps(x0 + i)));
        }
        for (; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

COMPUTE_TARGET_AVX2 void verletCorrectAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel,
                                           const Data::Cpu::Field<Force>& force,
                                           const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                                           const Data::Cpu::Field<InvMass>& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float halfDt = 0.5f * p.dt;
    const __m256 vHalf = _mm256_set1_ps(halfDt);
    for (size_t a = 0; a < Data::Cpu::Field<Vel>::ColumnCount; ++a) {
        float* v = vel.column(a).data();
        const float* f = force.column(a).data();
        const float* pf = prevForce.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 sumF = _mm256_add_ps(_mm256_loadu_ps(pf + i), _mm256_loadu_ps(f + i));
            const __m256 scale = _mm256_mul_ps(vHalf, _mm256_loadu_ps(invM + i));
            _mm256_storeu_ps(v + i, _mm256_fmadd_ps(sumF, scale, _mm256_loadu_ps(v + i)));
        }
        for (; i < end; ++i) v[i] += (pf[i] + f[i]) * (halfDt * invM[i]);
    }
}
#else
void verletPredictAvx2(Compute::CpuPass&, const Data::Cpu::Field<Pos>&, Compute::Write<Data::Cpu::Field<Pos>>,
                       const Data::Cpu::Field<Vel>&, const Compute::Initial<Data::Cpu::Field<Force>>&,
                       const Data::Cpu::Field<InvMass>&, const StepParams&) {
    throw Lattice::Exception<VerletPredict>("AVX2 implementation is unavailable on this architecture");
}

void verletCorrectAvx2(Compute::CpuPass&, Data::Cpu::Field<Vel>&, const Data::Cpu::Field<Force>&,
                       const Compute::Initial<Data::Cpu::Field<Force>>&, const Data::Cpu::Field<InvMass>&,
                       const StepParams&) {
    throw Lattice::Exception<VerletCorrect>("AVX2 implementation is unavailable on this architecture");
}
#endif

} // namespace Integrators::Cpu
