#include <lattice-test/Tests.hpp>
#include <cstring>
#include <functional>
#include <integrators/Stages.hpp>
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

float value(size_t row, int salt) { return float((row * 7 + size_t(salt) * 13) % 11) * 0.25f - 1.0f; }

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

}

// Rows of a part split over threads of a team give the same versions as on one thread.
TEST(Integrators_halves_on_threads_match_one_thread, Lattice::Fixture) {
    const auto fieldsAfter = [&](uint32_t workers) {
        Fields fields;
        const auto pos = fields.publish<Pos>(0, [](size_t row, int axis) { return value(row, axis + 1); });
        const auto vel = fields.publish<Vel>(0, [](size_t row, int axis) { return value(row, axis + 4); });
        const auto force = fields.publish<Force>(0, [](size_t row, int axis) { return value(row, axis + 7); });
        const auto mass = fields.publish<InvMass>(0, [](size_t row, int) { return 0.5f + float(row % 3); });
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
