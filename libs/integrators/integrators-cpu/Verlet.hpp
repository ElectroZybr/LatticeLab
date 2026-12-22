#pragma once

#include <compute-cpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Cpu {

void verletPredictScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                         Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void verletCorrectScalar(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                         const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                         const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void verletPredictAvx2(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& prevPos,
                       Compute::Write<Data::Cpu::Field<Pos>> pos, const Data::Cpu::Field<Vel>& vel,
                       const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                       const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

void verletCorrectAvx2(Compute::CpuPass& pass, Data::Cpu::Field<Vel>& vel, const Data::Cpu::Field<Force>& force,
                       const Compute::Initial<Data::Cpu::Field<Force>>& prevForce,
                       const Data::Cpu::Field<InvMass>& invMass, const StepParams& p);

} // namespace Integrators::Cpu
