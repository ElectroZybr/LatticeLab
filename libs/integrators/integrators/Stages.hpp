#pragma once

#include <parallel/Stage.hpp>
#include <parallelcpu/Kernel.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

namespace Integrators {

/// Силы, с которыми начался шаг: та версия поля Force, что была до первой половины. Своего
/// хранилища у них нет — версии неизменяемы, прежняя никуда не делась.
using PrevForce = Parallel::StepStart<Force>;

/// Схема из двух половин вокруг остальных стадий шага (Verlet, KDK): половины — дети её узла и
/// читают её шаг по времени.
struct Scheme final : ParticleDynamics::IntegratorAPI {
    size_t before() const override { return 1; }
    float dt = 0.01f;
};

/// Verlet, первая половина: частицы — по скоростям и силам начала шага, силы — с нуля.
struct VerletPredict final : Parallel::StageModelAPI {
    explicit VerletPredict(const float& dt) : dt(dt) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel, Force, InvMass>(), .writes = Parallel::fields<Pos, Force>()};
    }
    const float& dt;
};

/// Verlet, вторая половина: скорости — по силам начала и конца шага.
struct VerletCorrect final : Parallel::StageModelAPI {
    explicit VerletCorrect(const float& dt) : dt(dt) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Vel, Force, PrevForce, InvMass>(), .writes = Parallel::fields<Vel>()};
    }
    const float& dt;
};

/// KDK, первая половина: полтолчка, дрейф и силы с нуля — один проход по строкам.
struct KdkKickDrift final : Parallel::StageModelAPI {
    explicit KdkKickDrift(const float& dt) : dt(dt) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel, Force, InvMass>(), .writes = Parallel::fields<Pos, Vel, Force>()};
    }
    const float& dt;
};

/// KDK, вторая половина: полтолчка по новым силам.
struct KdkKick final : Parallel::StageModelAPI {
    explicit KdkKick(const float& dt) : dt(dt) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Vel, Force, InvMass>(), .writes = Parallel::fields<Vel>()};
    }
    const float& dt;
};

namespace Cpu {

// Ядра половин над строками части: подвижные считаются, неподвижные переписываются.

class VerletPredict final : public Parallel::Cpu::KernelAPI {
public:
    VerletPredict(const Integrators::VerletPredict& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override;

private:
    const Integrators::VerletPredict& model_;
    const ParticleDynamics::Particles& particles_;
};

class VerletCorrect final : public Parallel::Cpu::KernelAPI {
public:
    VerletCorrect(const Integrators::VerletCorrect& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override;

private:
    const Integrators::VerletCorrect& model_;
    const ParticleDynamics::Particles& particles_;
};

class KdkKickDrift final : public Parallel::Cpu::KernelAPI {
public:
    KdkKickDrift(const Integrators::KdkKickDrift& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override;

private:
    const Integrators::KdkKickDrift& model_;
    const ParticleDynamics::Particles& particles_;
};

class KdkKick final : public Parallel::Cpu::KernelAPI {
public:
    KdkKick(const Integrators::KdkKick& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override;

private:
    const Integrators::KdkKick& model_;
    const ParticleDynamics::Particles& particles_;
};

}
}
