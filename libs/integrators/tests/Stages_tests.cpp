#include <lattice-test/Tests.hpp>
#include <cstring>
#include <functional>
#include <integrators/KDK.hpp>
#include <integrators/Stages.hpp>
#include <integrators/Verlet.hpp>
#include <tasks/Team.hpp>
#include <transfercpu/Domain.hpp>

using namespace ParticleDynamics;

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

struct Rest final : Lattice::PipelineAPI {
    std::function<void()> work;
    void run() override { work(); }
};

float value(size_t row, int salt) { return float((row * 7 + size_t(salt) * 13) % 11) * 0.25f - 1.0f; }

/// Ten particles, the last three fixed; forces of the start of the step already in place.
void seed(ParticleStorage& storage) {
    for (size_t i = 0; i < 10; ++i) {
        const size_t row =
            storage.add({value(i, 1), value(i, 2), value(i, 3)}, {value(i, 4), value(i, 5), value(i, 6)}, i >= 7);
        storage.at<InvMass>(row) = 0.5f + float(i % 3);
        storage.set<Force>({value(i, 7), value(i, 8), value(i, 9)}, row);
    }
}
glm::vec3 restForce(size_t row) { return {value(row, 10), value(row, 11), value(row, 12)}; }

/// The same particles in two parts: rows 0–5 (all mobile) and 6–9 (one mobile, three fixed).
struct Fields {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Particles particles{{.parts = 2, .capacity = 8}};
    const size_t first[2] = {0, 6};

    Fields() {
        particles.setRows(0, 6, 6);
        particles.setRows(1, 4, 1);
        particles.parts().add<Pos>({.buffers = 4});
        particles.parts().add<Vel>({.buffers = 4});
        particles.parts().add<Force>({.buffers = 4});
        particles.parts().add<InvMass>({.buffers = 4});
    }
    ~Fields() { particles.parts().close(); }

    /// A new version of a field from rows of `get(row, column)`.
    template<class Field, class Get>
    Transfer::Snapshot publish(size_t part, Get get) {
        auto& versions = particles.parts().field<Field>(part);
        auto write = versions.write(host);
        REQUIRE((write.has_value()), "a free buffer for the version");
        const auto view = Data::Cpu::write<Field>(*write, particles.rows(part));
        for (size_t i = 0; i < particles.rows(part); ++i) {
            if constexpr (Data::Field<Field>::columns == 3) {
                view.template column<typename Field::X>()[i] = get(first[part] + i, 0);
                view.template column<typename Field::Y>()[i] = get(first[part] + i, 1);
                view.template column<typename Field::Z>()[i] = get(first[part] + i, 2);
            } else {
                view.template column<Field>()[i] = get(first[part] + i, 0);
            }
        }
        return versions.publish(std::move(*write));
    }
    template<class Field>
    Transfer::ReadLease lease(size_t part, const Transfer::Snapshot& version) {
        return particles.parts().field<Field>(part).read(version, host).read();
    }
};

template<class>
using Lease = std::optional<Transfer::WriteLease>;

/// Runs a kernel over a part in two pieces of rows and publishes what it wrote.
template<class... Written>
auto run(Fields& fields, Parallel::Cpu::KernelAPI& kernel, Parallel::Cpu::PartIo& io) {
    std::tuple<Lease<Written>...> writes{fields.particles.parts().field<Written>(io.part()).write(fields.host)...};
    std::apply([&](auto&... write) { (io.template output<Written>(*write), ...); }, writes);
    kernel.run(io, 0, 3);
    kernel.run(io, 3, io.rows());
    return std::apply(
        [&](auto&... write) {
            return std::tuple{fields.particles.parts().field<Written>(io.part()).publish(std::move(*write))...};
        },
        writes);
}

template<class Field>
bool same(Fields& fields, size_t part, const Transfer::Snapshot& version, const ParticleStorage& storage) {
    const auto view = Data::Cpu::read<Field>(fields.lease<Field>(part, version), fields.particles.rows(part));
    for (size_t i = 0; i < view.rows(); ++i) {
        const auto expected = storage.get<Field>(fields.first[part] + i);
        const float got[3] = {view.template column<typename Field::X>()[i],
                              view.template column<typename Field::Y>()[i],
                              view.template column<typename Field::Z>()[i]};
        if (std::memcmp(got, &expected, sizeof(got)) != 0) return false;
    }
    return true;
}

const Tasks::Team& team() {
    static Tasks::Pool pool{4};
    static const Tasks::Team team{pool, 0, 1};
    return team;
}

const auto fromStorage = [](const ParticleStorage& storage, auto field) {
    using Field = decltype(field);
    return [&storage](size_t row, int axis) {
        if constexpr (std::is_same_v<Field, InvMass>)
            return storage.at<InvMass>(row);
        else
            return storage.get<Field>(row)[axis];
    };
};

}

// The halves of Verlet over fields of parts give the step of Verlet over a SoA, bit for bit:
// the previous forces are the version of Force the step began with.
TEST(Integrators_verlet_halves_over_parts_match_the_soa_step, Lattice::Fixture) {
    ParticleStorage storage;
    seed(storage);
    Fields fields;
    std::vector<std::array<Transfer::Snapshot, 4>> start;
    for (size_t part = 0; part < 2; ++part)
        start.push_back({fields.publish<Pos>(part, fromStorage(storage, Pos{})),
                         fields.publish<Vel>(part, fromStorage(storage, Vel{})),
                         fields.publish<Force>(part, fromStorage(storage, Force{})),
                         fields.publish<InvMass>(part, fromStorage(storage, InvMass{}))});
    {
        Rest rest;
        rest.work = [&] {
            for (size_t row = 0; row < storage.size(); ++row) storage.set<Force>(restForce(row), row);
        };
        Integrators::Verlet verlet{storage, rest, team()};
        verlet.dt = 0.1f;
        verlet.run();
    }
    Integrators::Timestep step{.dt = 0.1f};
    Integrators::VerletPredict predictModel{step};
    Integrators::VerletCorrect correctModel{step};
    Integrators::Cpu::VerletPredict predict{predictModel, fields.particles};
    Integrators::Cpu::VerletCorrect correct{correctModel, fields.particles};
    for (size_t part = 0; part < 2; ++part) {
        const auto& [pos, vel, force, invMass] = start[part];
        const auto rows = fields.particles.rows(part);
        const auto posLease = fields.lease<Pos>(part, pos), velLease = fields.lease<Vel>(part, vel);
        const auto forceLease = fields.lease<Force>(part, force), massLease = fields.lease<InvMass>(part, invMass);
        Parallel::Cpu::PartIo first{part, rows};
        first.input<Pos>(part, posLease, rows);
        first.input<Vel>(part, velLease, rows);
        first.input<Force>(part, forceLease, rows);
        first.input<InvMass>(part, massLease, rows);
        const auto [moved, cleared] = run<Pos, Force>(fields, predict, first);
        const auto clearedLease = fields.lease<Force>(part, cleared);
        const float clearedLast = Data::Cpu::read<Force>(clearedLease, rows).column<Force::X>()[rows - 1];
        REQUIRE((clearedLast == 0.0f), "the first half clears the forces");
        const auto restVersion = fields.publish<Force>(part, [](size_t row, int axis) { return restForce(row)[axis]; });
        const auto restLease = fields.lease<Force>(part, restVersion);
        Parallel::Cpu::PartIo second{part, rows};
        second.input<Vel>(part, velLease, rows);
        second.input<Force>(part, restLease, rows);
        second.input<Integrators::PrevForce>(part, forceLease, rows);
        second.input<InvMass>(part, massLease, rows);
        const auto [kicked] = run<Vel>(fields, correct, second);
        REQUIRE((same<Pos>(fields, part, moved, storage) && same<Vel>(fields, part, kicked, storage)),
                "positions and velocities equal the SoA step");
    }
}

TEST(Integrators_kdk_halves_over_parts_match_the_soa_step, Lattice::Fixture) {
    ParticleStorage storage;
    seed(storage);
    Fields fields;
    std::vector<std::array<Transfer::Snapshot, 4>> start;
    for (size_t part = 0; part < 2; ++part)
        start.push_back({fields.publish<Pos>(part, fromStorage(storage, Pos{})),
                         fields.publish<Vel>(part, fromStorage(storage, Vel{})),
                         fields.publish<Force>(part, fromStorage(storage, Force{})),
                         fields.publish<InvMass>(part, fromStorage(storage, InvMass{}))});
    {
        Rest rest;
        rest.work = [&] {
            for (size_t row = 0; row < storage.size(); ++row) storage.set<Force>(restForce(row), row);
        };
        Integrators::KDK kdk{storage, rest, team()};
        kdk.dt = 0.1f;
        kdk.run();
    }
    Integrators::Timestep step{.dt = 0.1f};
    Integrators::KdkKickDrift firstModel{step};
    Integrators::KdkKick secondModel{step};
    Integrators::Cpu::KdkKickDrift kickDrift{firstModel, fields.particles};
    Integrators::Cpu::KdkKick kick{secondModel, fields.particles};
    for (size_t part = 0; part < 2; ++part) {
        const auto& [pos, vel, force, invMass] = start[part];
        const auto rows = fields.particles.rows(part);
        const auto posLease = fields.lease<Pos>(part, pos), velLease = fields.lease<Vel>(part, vel);
        const auto forceLease = fields.lease<Force>(part, force), massLease = fields.lease<InvMass>(part, invMass);
        Parallel::Cpu::PartIo first{part, rows};
        first.input<Pos>(part, posLease, rows);
        first.input<Vel>(part, velLease, rows);
        first.input<Force>(part, forceLease, rows);
        first.input<InvMass>(part, massLease, rows);
        const auto [moved, halfKicked, cleared] = run<Pos, Vel, Force>(fields, kickDrift, first);
        const auto halfLease = fields.lease<Vel>(part, halfKicked);
        const auto restVersion = fields.publish<Force>(part, [](size_t row, int axis) { return restForce(row)[axis]; });
        const auto restLease = fields.lease<Force>(part, restVersion);
        Parallel::Cpu::PartIo second{part, rows};
        second.input<Vel>(part, halfLease, rows);
        second.input<Force>(part, restLease, rows);
        second.input<InvMass>(part, massLease, rows);
        const auto [kicked] = run<Vel>(fields, kick, second);
        REQUIRE((same<Pos>(fields, part, moved, storage) && same<Vel>(fields, part, kicked, storage)),
                "positions and velocities equal the SoA step");
    }
}

// Rows of a part split over threads of a team give the same versions as on one thread.
TEST(Integrators_halves_on_threads_match_one_thread, Lattice::Fixture) {
    ParticleStorage storage;
    seed(storage);
    const auto fieldsAfter = [&](uint32_t workers) {
        Fields fields;
        const auto pos = fields.publish<Pos>(0, fromStorage(storage, Pos{}));
        const auto vel = fields.publish<Vel>(0, fromStorage(storage, Vel{}));
        const auto force = fields.publish<Force>(0, fromStorage(storage, Force{}));
        const auto mass = fields.publish<InvMass>(0, fromStorage(storage, InvMass{}));
        const auto posLease = fields.lease<Pos>(0, pos), velLease = fields.lease<Vel>(0, vel);
        const auto forceLease = fields.lease<Force>(0, force), massLease = fields.lease<InvMass>(0, mass);
        Integrators::Timestep step{.dt = 0.1f};
        Integrators::KdkKickDrift model{step};
        Integrators::Cpu::KdkKickDrift kernel{model, fields.particles};
        Parallel::Cpu::PartIo io{0, 6};
        io.input<Pos>(0, posLease, 6);
        io.input<Vel>(0, velLease, 6);
        io.input<Force>(0, forceLease, 6);
        io.input<InvMass>(0, massLease, 6);
        auto nextPos = fields.particles.parts().field<Pos>(0).write(fields.host);
        auto nextVel = fields.particles.parts().field<Vel>(0).write(fields.host);
        auto cleared = fields.particles.parts().field<Force>(0).write(fields.host);
        io.output<Pos>(*nextPos);
        io.output<Vel>(*nextVel);
        io.output<Force>(*cleared);
        static Tasks::Pool pool{4};
        const Tasks::Team team{pool, workers, 1};
        Parallel::Cpu::run(team, kernel, io);
        std::vector<float> result;
        const auto keep = [&](std::span<const float> column) {
            result.insert(result.end(), column.begin(), column.end());
        };
        const auto p = Data::Cpu::write<Pos>(*nextPos, 6);
        const auto v = Data::Cpu::write<Vel>(*nextVel, 6);
        keep(p.column<Pos::X>()), keep(p.column<Pos::Y>()), keep(p.column<Pos::Z>());
        keep(v.column<Vel::X>()), keep(v.column<Vel::Y>()), keep(v.column<Vel::Z>());
        return result;
    };
    REQUIRE((fieldsAfter(1) == fieldsAfter(4)), "the same bytes on one and on four threads");
}
