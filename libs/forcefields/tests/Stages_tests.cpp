#include <lattice-test/Tests.hpp>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <forcefieldscpu/Stages.hpp>
#include <transfercpu/Domain.hpp>

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

const Tasks::Team& team() {
    static Tasks::Pool pool{4};
    static const Tasks::Team team{pool, 0, 1};
    return team;
}

/// Particles in one table and in two parts of fields: rows 0–5 all mobile, 6–9 one mobile.
struct Table {
    std::vector<glm::vec3> pos, force;
    template<class Field>
    glm::vec3 get(size_t row) const {
        return std::is_same_v<Field, Pos> ? pos[row] : force[row];
    }
};

struct Twins {
    Table storage;
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    ParticleDynamics::Particles particles{{.parts = 2, .capacity = 8}};
    const size_t first[2] = {0, 6};
    std::deque<Transfer::ReadLease> held;

    template<class Seed>
    explicit Twins(Seed seed) {
        seed(storage);
        particles.setRows(0, 6, 6);
        particles.setRows(1, 4, 1);
        particles.parts().add<Pos>({.buffers = 4});
        particles.parts().add<Vel>({.buffers = 4});
        particles.parts().add<Force>({.buffers = 4});
    }
    ~Twins() {
        held.clear();
        particles.parts().close();
    }
    /// The field of a part as it is in the SoA now.
    template<class Field>
    const Transfer::ReadLease& snapshot(size_t part) {
        auto& versions = particles.parts().field<Field>(part);
        auto write = versions.write(host);
        const auto view = Data::Cpu::write<Field>(*write, particles.rows(part));
        for (size_t i = 0; i < view.rows(); ++i) {
            const auto value = storage.get<Field>(first[part] + i);
            view.template column<typename Field::X>()[i] = value.x;
            view.template column<typename Field::Y>()[i] = value.y;
            view.template column<typename Field::Z>()[i] = value.z;
        }
        const auto version = versions.publish(std::move(*write));
        return held.emplace_back(versions.read(version, host).read());
    }
    /// A kernel over a part on the team; `Written` come out as new versions, compared with the SoA.
    template<class... Written>
    bool matches(Parallel::Cpu::KernelAPI& kernel, Parallel::Cpu::PartIo& io) {
        std::array<std::optional<Transfer::WriteLease>, sizeof...(Written)> writes{
            particles.parts().field<Written>(io.part()).write(host)...};
        size_t at = 0;
        (io.template output<Written>(*writes[at++]), ...);
        Parallel::Cpu::run(team(), kernel, io);
        at = 0;
        return (same<Written>(io.part(), *writes[at++]) && ...);
    }
    template<class Field>
    bool same(size_t part, Transfer::WriteLease& lease) {
        const auto view = Data::Cpu::write<Field>(lease, particles.rows(part));
        for (size_t i = 0; i < view.rows(); ++i) {
            const auto expected = storage.get<Field>(first[part] + i);
            const float got[3] = {view.template column<typename Field::X>()[i],
                                  view.template column<typename Field::Y>()[i],
                                  view.template column<typename Field::Z>()[i]};
            if (std::memcmp(got, &expected, sizeof(got)) != 0) return false;
        }
        return true;
    }
};

void seed(Table& table) {
    for (size_t i = 0; i < 10; ++i) {
        const float t = float(i) * 1.3f;
        table.pos.push_back({0.4f * std::cos(t), 0.4f * std::sin(t), 0.05f * float(i)});
        table.force.push_back({0.1f * float(i), -0.2f, 0.3f});
    }
}

/// The reference: the pair forces of the mobile rows 0–6 of the table against all its rows.
void addPairForces(const ForceFields::LennardJones& potential, const Boundaries::Space& space, Table& table) {
    std::vector<float> x, y, z, fx, fy, fz;
    for (size_t i = 0; i < table.pos.size(); ++i) {
        x.push_back(table.pos[i].x), y.push_back(table.pos[i].y), z.push_back(table.pos[i].z);
        fx.push_back(table.force[i].x), fy.push_back(table.force[i].y), fz.push_back(table.force[i].z);
    }
    ForceFields::Cpu::addPairForces(potential, space, {x, y, z}, {fx, fy, fz}, 0, 7);
    for (size_t i = 0; i < table.force.size(); ++i) table.force[i] = {fx[i], fy[i], fz[i]};
}

}

// Pairs over fields of two parts — every row against all rows of both parts — give the forces
// of the same rows in one table, bit for bit.
TEST(ForceFields_pairs_over_parts_match_the_soa_stage, Lattice::Fixture) {
    const Boundaries::Space space{glm::vec3(-1.0f), glm::vec3(2.0f), glm::bvec3(true, false, false)};
    Twins twins{seed};
    ForceFields::Pairs model{space};
    ForceFields::Cpu::Pairs kernel{model, twins.particles};
    std::vector<Parallel::Cpu::PartIo> io;
    const Transfer::ReadLease* positions[2] = {&twins.snapshot<Pos>(0), &twins.snapshot<Pos>(1)};
    for (size_t part = 0; part < 2; ++part) {
        io.emplace_back(part, twins.particles.rows(part));
        for (size_t other = 0; other < 2; ++other)
            io.back().input<Pos>(other, *positions[other], twins.particles.rows(other));
        io.back().input<Force>(part, twins.snapshot<Force>(part), twins.particles.rows(part));
    }
    addPairForces(model.potential, space, twins.storage);
    REQUIRE((model.access().reach == Parallel::Reach::All));
    REQUIRE((twins.matches<Force>(kernel, io[0]) && twins.matches<Force>(kernel, io[1])), "pair forces");
}
