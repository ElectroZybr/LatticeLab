#pragma once

#include <parallel/Stage.hpp>
#include <parallelcpu/Kernel.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

namespace Integrators {

/// Шаг по времени, общий для половин одной схемы.
struct Timestep { float dt = 0.01f; };

/// Силы, с которыми начался шаг: та версия поля Force, что была до первой половины. Своего
/// хранилища у них нет — версии неизменяемы, прежняя никуда не делась.
using PrevForce = Parallel::StepStart<Force>;

/// Схема из двух половин вокруг остальных стадий шага (Verlet, KDK): половины — дети её узла.
struct Scheme final : ParticleDynamics::IntegratorAPI {
    size_t before() const override { return 1; }
    Timestep step;
};

/// Verlet, первая половина: частицы — по скоростям и силам начала шага, силы — с нуля.
struct VerletPredict final : Parallel::StageModelAPI {
    explicit VerletPredict(const Timestep& step) : step(step) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel, Force, InvMass>(), .writes = Parallel::fields<Pos, Force>()};
    }
    const Timestep& step;
};

/// Verlet, вторая половина: скорости — по силам начала и конца шага.
struct VerletCorrect final : Parallel::StageModelAPI {
    explicit VerletCorrect(const Timestep& step) : step(step) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Vel, Force, PrevForce, InvMass>(), .writes = Parallel::fields<Vel>()};
    }
    const Timestep& step;
};

/// KDK, первая половина: полтолчка, дрейф и силы с нуля — один проход по строкам.
struct KdkKickDrift final : Parallel::StageModelAPI {
    explicit KdkKickDrift(const Timestep& step) : step(step) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel, Force, InvMass>(), .writes = Parallel::fields<Pos, Vel, Force>()};
    }
    const Timestep& step;
};

/// KDK, вторая половина: полтолчка по новым силам.
struct KdkKick final : Parallel::StageModelAPI {
    explicit KdkKick(const Timestep& step) : step(step) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Vel, Force, InvMass>(), .writes = Parallel::fields<Vel>()};
    }
    const Timestep& step;
};

namespace Cpu {

/// Ядро половины схемы над строками части: подвижные считаются, неподвижные переписываются.
template<class Model>
class Half final : public Parallel::Cpu::KernelAPI {
public:
    Half(const Model& model, const ParticleDynamics::Particles& particles) : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override;

private:
    const Model& model_;
    const ParticleDynamics::Particles& particles_;
};

using VerletPredict = Half<Integrators::VerletPredict>;
using VerletCorrect = Half<Integrators::VerletCorrect>;
using KdkKickDrift = Half<Integrators::KdkKickDrift>;
using KdkKick = Half<Integrators::KdkKick>;

template<>
void VerletPredict::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end);
template<>
void VerletCorrect::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end);
template<>
void KdkKickDrift::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end);
template<>
void KdkKick::run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end);

}
}
