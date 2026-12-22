#pragma once

#include <compute-cpu/Pass.hpp>
#include <integrators/Verlet.hpp>

namespace Compute {
class Runtime;
}

namespace Integrators::Cpu {

void verletPredictScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                         Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void verletCorrectScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

#if defined(__x86_64__) || defined(_M_X64)
void verletPredictAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                       Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                       const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                       const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void verletCorrectAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                       const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                       const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);
#endif

/// Регистрирует CPU-реализации Verlet (`scalar`, а на x86_64 также `avx2`) в каталоге `Runtime`.
void registerVerlet(Compute::Runtime& rt);

} // namespace Integrators::Cpu
