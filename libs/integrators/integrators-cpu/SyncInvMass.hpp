#pragma once

#include <compute-cpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Cpu {

inline void syncInvMassScalar(Compute::CpuPass& pass, const Data::Cpu::Field<DataId>& dataId,
                              const Data::Cpu::Field<ElementMass>& masses,
                              Compute::Write<Data::Cpu::Field<InvMass>> invMass) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto ids = dataId.column();
    const auto mass = masses.column();
    const size_t nTypes = masses.rows();
    auto dst = invMass.column();
    if (nTypes == 0) {
        for (size_t i = begin; i < end; ++i) dst[i] = 1.0f;
        return;
    }
    for (size_t i = begin; i < end; ++i) {
        const uint32_t id = ids[i];
        const float m = id < nTypes ? mass[id] : 0.0f;
        dst[i] = m > 0.0f ? (1.0f / m) : 0.0f;
    }
}

} // namespace Integrators::Cpu
