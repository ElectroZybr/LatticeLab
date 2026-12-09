#pragma once

#include <algorithm>
#include <vector>

#include <boundaries/Space.hpp>
#include <parallel/Stage.hpp>
#include <parallelcpu/Kernel.hpp>
#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

#include "Pairs.hpp"

namespace ForceFields {

/// Леннард-Джонс между всеми частицами перебором: подвижные чувствуют все строки всех частей.
struct Pairs final : Parallel::StageModelAPI {
    explicit Pairs(const Boundaries::Space& space) : space(space) {}
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Force>(),
                .writes = Parallel::fields<Force>(),
                .reach = Parallel::Reach::All};
    }
    LennardJones potential{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};
    /// The step these defaults keep the energy at (ClassicMD.tests): the repulsion is steep.
    static constexpr float StableStep = 0.002f;
    const Boundaries::Space& space;
};

namespace Cpu {

class Pairs final : public Parallel::Cpu::KernelAPI {
public:
    Pairs(const ForceFields::Pairs& model, const ParticleDynamics::Particles& particles)
        : model_(model), particles_(particles) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto force = io.write<Force>();
        Data::carry(force, io.read<Force>(), begin, end);
        std::vector<Positions> parts;
        for (size_t part = 0; part < particles_.parts().count(); ++part) {
            if (particles_.rows(part) == 0) {
                parts.push_back({});
                continue;
            }
            const auto pos = io.read<Pos>(part);
            parts.push_back({pos.column<Pos::X>(), pos.column<Pos::Y>(), pos.column<Pos::Z>()});
        }
        const size_t mobile = std::clamp(particles_.mobile(io.part()), begin, end);
        addPairForces(model_.potential, model_.space, parts, io.part(),
                      {force.column<Force::X>(), force.column<Force::Y>(), force.column<Force::Z>()}, begin, mobile);
    }

private:
    const ForceFields::Pairs& model_;
    const ParticleDynamics::Particles& particles_;
};

}
}
