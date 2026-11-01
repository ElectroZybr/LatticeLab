#include "Stages.hpp"

#include <algorithm>

namespace Integrators::Cpu {
template<>
void VerletPredict::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) {
    const auto pos = io.read<Pos>();
    const auto vel = io.read<Vel>();
    const auto force = io.read<Force>();
    const auto invMass = io.read<InvMass>().column<InvMass>();
    const auto next = io.write<Pos>();
    const auto cleared = io.write<Force>();
    const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
    const float dt = model_.step.dt;
    const auto move = [&]<class P, class V, class F>() {
        const auto x = pos.column<P>(), v = vel.column<V>(), f = force.column<F>();
        const auto out = next.column<P>();
        for (size_t i = begin; i < mobile; ++i) out[i] = x[i] + (v[i] + f[i] * invMass[i] * 0.5f * dt) * dt;
    };
    move.operator()<Pos::X, Vel::X, Force::X>();
    move.operator()<Pos::Y, Vel::Y, Force::Y>();
    move.operator()<Pos::Z, Vel::Z, Force::Z>();
    Data::carry(next, pos, mobile, end);
    for (const auto column : {cleared.column<Force::X>(), cleared.column<Force::Y>(), cleared.column<Force::Z>()})
        std::fill(column.begin() + begin, column.begin() + end, 0.0f);
}

template<>
void VerletCorrect::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) {
    const auto vel = io.read<Vel>();
    const auto force = io.read<Force>();
    const auto prev = io.read<PrevForce>();
    const auto invMass = io.read<InvMass>().column<InvMass>();
    const auto next = io.write<Vel>();
    const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
    const float dt = model_.step.dt;
    const auto kick = [&]<class V, class F>() {
        const auto v = vel.column<V>(), f = force.column<F>(), pf = prev.column<F>();
        const auto out = next.column<V>();
        for (size_t i = begin; i < mobile; ++i) out[i] = v[i] + (pf[i] + f[i]) * (0.5f * dt * invMass[i]);
    };
    kick.operator()<Vel::X, Force::X>();
    kick.operator()<Vel::Y, Force::Y>();
    kick.operator()<Vel::Z, Force::Z>();
    Data::carry(next, vel, mobile, end);
}

template<>
void KdkKickDrift::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) {
    const auto pos = io.read<Pos>();
    const auto vel = io.read<Vel>();
    const auto force = io.read<Force>();
    const auto invMass = io.read<InvMass>().column<InvMass>();
    const auto nextPos = io.write<Pos>();
    const auto nextVel = io.write<Vel>();
    const auto cleared = io.write<Force>();
    const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
    const float dt = model_.step.dt;
    const auto drift = [&]<class P, class V, class F>() {
        const auto x = pos.column<P>(), v = vel.column<V>(), f = force.column<F>();
        const auto outX = nextPos.column<P>(), outV = nextVel.column<V>();
        for (size_t i = begin; i < mobile; ++i) {
            outV[i] = v[i] + f[i] * invMass[i] * 0.5f * dt;
            outX[i] = x[i] + outV[i] * dt;
        }
    };
    drift.operator()<Pos::X, Vel::X, Force::X>();
    drift.operator()<Pos::Y, Vel::Y, Force::Y>();
    drift.operator()<Pos::Z, Vel::Z, Force::Z>();
    Data::carry(nextPos, pos, mobile, end);
    Data::carry(nextVel, vel, mobile, end);
    for (const auto column : {cleared.column<Force::X>(), cleared.column<Force::Y>(), cleared.column<Force::Z>()})
        std::fill(column.begin() + begin, column.begin() + end, 0.0f);
}

template<>
void KdkKick::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) {
    const auto vel = io.read<Vel>();
    const auto force = io.read<Force>();
    const auto invMass = io.read<InvMass>().column<InvMass>();
    const auto next = io.write<Vel>();
    const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
    const float dt = model_.step.dt;
    const auto kick = [&]<class V, class F>() {
        const auto v = vel.column<V>(), f = force.column<F>();
        const auto out = next.column<V>();
        for (size_t i = begin; i < mobile; ++i) out[i] = v[i] + f[i] * invMass[i] * 0.5f * dt;
    };
    kick.operator()<Vel::X, Force::X>();
    kick.operator()<Vel::Y, Force::Y>();
    kick.operator()<Vel::Z, Force::Z>();
    Data::carry(next, vel, mobile, end);
}

}
