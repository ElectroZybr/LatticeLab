#pragma once

#include <compute-cpu/Pass.hpp>
#include <integrators/Kdk.hpp>

namespace Compute {
class Runtime;
}

namespace Integrators::Cpu {

void kdkKickDriftScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                        Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                        const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                        const StepParams& p);

void kdkKickScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                   const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

#if defined(__x86_64__) || defined(_M_X64)
void kdkKickDriftAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                      Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                      const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                      const StepParams& p);

void kdkKickAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                 const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);
#endif

/// Регистрирует CPU-реализации KDK (`scalar`, а на x86_64 также `avx2`) в каталоге `Runtime`.
void registerKdk(Compute::Runtime& rt);

} // namespace Integrators::Cpu
