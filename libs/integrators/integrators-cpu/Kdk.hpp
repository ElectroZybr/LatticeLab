#pragma once

#include <compute-cpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Cpu {

void kdkKickDriftScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                        Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                        const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                        const StepParams& p);

void kdkKickScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                   const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void kdkKickDriftAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                      Compute::Write<Data::Cpu::Field<Pos>> pos, Data::Cpu::Field<Vel>& vel,
                      const Data::Cpu::Field<Force>& force, const Data::Cpu::Field<InvMass>& invMass,
                      const StepParams& p);

void kdkKickAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                 const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

} // namespace Integrators::Cpu
