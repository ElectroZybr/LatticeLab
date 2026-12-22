#pragma once

#include <algorithm>

#include <parallel/Stage.hpp>
#include <parallelcpu/Kernel.hpp>
#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

#include "WallLaws.hpp"
#include "Wrap.hpp"

namespace Boundaries {

/// Заворот позиций подвижных частиц в коробку по её периодическим осям.
struct Wrap final : Parallel::StageModelAPI {
    explicit Wrap(const Geometry::Space& space) : space(space) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos>(), .writes = Parallel::fields<Pos>()};
    }
    const Geometry::Space& space;
};

/// Жёсткие стенки: частица в стенке — на поверхность, нормальная скорость отражается.
struct WallConstraint final : Parallel::StageModelAPI {
    explicit WallConstraint(Cpu::WallLaws& laws) : laws(laws) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel>(), .writes = Parallel::fields<Pos, Vel>()};
    }
    std::string_view stageName() const override { return "boundary/walls"; }
    void prepare() override { walls = &laws.walls(); }
    Cpu::WallLaws& laws;
    const Cpu::Walls* walls = nullptr;
};

/// Мягкие стенки: сила слоя у поверхности прибавляется к силам.
struct WallForce final : Parallel::StageModelAPI {
    explicit WallForce(Cpu::WallLaws& laws) : laws(laws) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Force>(), .writes = Parallel::fields<Force>()};
    }
    std::string_view stageName() const override { return "forces/walls"; }
    void prepare() override { walls = &laws.walls(); }
    Cpu::WallLaws& laws;
    const Cpu::Walls* walls = nullptr;
};

namespace Cpu {

class Wrap final : public Parallel::Cpu::KernelAPI {
public:
    Wrap(const Boundaries::Wrap& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto next = io.write<Pos>();
        Data::carry(next, io.read<Pos>(), begin, end);
        const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
        wrapPositions(model_.space, next.column<Pos::X>().subspan(begin, mobile - begin),
                      next.column<Pos::Y>().subspan(begin, mobile - begin),
                      next.column<Pos::Z>().subspan(begin, mobile - begin));
    }

private:
    const Boundaries::Wrap& model_;
    const ParticleDynamics::Particles& particles_;
};

class WallConstraint final : public Parallel::Cpu::KernelAPI {
public:
    WallConstraint(const Boundaries::WallConstraint& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.write<Pos>();
        const auto vel = io.write<Vel>();
        Data::carry(pos, io.read<Pos>(), begin, end);
        Data::carry(vel, io.read<Vel>(), begin, end);
        const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
        const auto rows = [&](std::span<float> column) { return column.subspan(begin, mobile - begin); };
        model_.walls->constrain({.x = rows(pos.column<Pos::X>()),
                                 .y = rows(pos.column<Pos::Y>()),
                                 .z = rows(pos.column<Pos::Z>()),
                                 .vx = rows(vel.column<Vel::X>()),
                                 .vy = rows(vel.column<Vel::Y>()),
                                 .vz = rows(vel.column<Vel::Z>())});
    }

private:
    const Boundaries::WallConstraint& model_;
    const ParticleDynamics::Particles& particles_;
};

class WallForce final : public Parallel::Cpu::KernelAPI {
public:
    WallForce(const Boundaries::WallForce& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.read<Pos>();
        const auto force = io.write<Force>();
        Data::carry(force, io.read<Force>(), begin, end);
        const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
        const auto rows = [&](auto column) { return column.subspan(begin, mobile - begin); };
        model_.walls->addForces(rows(pos.column<Pos::X>()), rows(pos.column<Pos::Y>()), rows(pos.column<Pos::Z>()),
                                rows(force.column<Force::X>()), rows(force.column<Force::Y>()),
                                rows(force.column<Force::Z>()));
    }

private:
    const Boundaries::WallForce& model_;
    const ParticleDynamics::Particles& particles_;
};

}
}
