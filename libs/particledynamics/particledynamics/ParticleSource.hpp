#pragma once

#include <data/Publication.hpp>
#include <parallel/Stage.hpp>

#include "Fields.hpp"
#include "Particles.hpp"

namespace ParticleDynamics {

/// A simulation's particles as their readers see them: fields of its parts published at the end
/// of a step (Data::Publication) — positions and the kind — and the table of kinds they index.
/// Readers take columns by name from the schemas of the fields, never the simulation's storage
/// or thread.
struct ParticleSourceAPI : Data::PublishedSource {
    virtual ~ParticleSourceAPI() = default;

    virtual Data::Publication& particles() = 0;
    /// A row per kind of particle, indexed by the kind column; null when the particles have no kinds.
    virtual Data::Table* kinds() { return nullptr; }

    Data::Publication& publication() override { return particles(); }
    Data::Table* lookup() override { return kinds(); }
};

/// The point of a step where readers get the particles: the latest versions of positions and
/// kinds of every part, without a copy. Versions of fields in the CPU memory `memory`.
template<class Kind>
class ParticleSource final : public ParticleSourceAPI, public Parallel::StageAPI {
public:
    ParticleSource(Particles& particles, Transfer::DomainAPI& memory, Data::Table* kinds = nullptr)
        : published_(particles.parts(), {particles.parts().id<Pos>(), particles.parts().id<Kind>()}, memory),
          kinds_(kinds) {
        run();
    }

    Parallel::StageAccess access() const override { return {.reads = Parallel::fields<Pos, Kind>()}; }
    void run() override { published_.publish(); }

    Data::Publication& particles() override { return published_; }
    Data::Table* kinds() override { return kinds_; }

private:
    Data::Publication published_;
    Data::Table* kinds_;
};

}
