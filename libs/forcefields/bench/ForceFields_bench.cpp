// Pair forces, brute force: `xmake run ForceFields.bench [name]`. Every row against every row,
// so the time grows as N²; the neighbour grid comes as another implementation of the same work.
#include <random>
#include <vector>

#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <forcefieldscpu/Pairs.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Particles { size_t n; };

// A liquid: one particle per σ³, the cutoff at 2.5 σ.
struct BruteForce : Lattice::Fixture {
    using Input = Particles;
    static constexpr bool Reuse = true;
    explicit BruteForce(const Input& input)
        : x(input.n), y(input.n), z(input.n), fx(input.n), fy(input.n), fz(input.n),
          space(glm::vec3(0.0f), glm::vec3(std::cbrt(float(input.n)) * potential.sigma), glm::bvec3(true)),
          team(Tasks::benchPool()) {
        std::mt19937 random(1);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        for (size_t i = 0; i < input.n; ++i) {
            x[i] = unit(random) * space.size().x;
            y[i] = unit(random) * space.size().y;
            z[i] = unit(random) * space.size().z;
        }
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        team.forRows(x.size(), x.size(), [&](size_t begin, size_t end) {
            ForceFields::Cpu::addPairForces(potential, space, {x, y, z}, {fx, fy, fz}, begin, end);
        });
    }
    ForceFields::LennardJones potential{.sigma = 0.2f, .cutoff = 0.5f};
    std::vector<float> x, y, z, fx, fy, fz;
    Boundaries::Space space;
    Tasks::Team team;
};
}

BENCH_GROUP(ForceFields) { bench.config.sizes = {1'000, 4'000, 16'000}; }

BENCH_WORK(ForceFields, LennardJones, Particles, "Lennard-Jones forces of N particles, periodic box") {
    work.input([](size_t n) { return Particles{n}; });
}
BENCH_IMPLEMENTATION(ForceFields, LennardJones, "cpu brute force", BruteForce) {
    impl.axis<Tasks::Workers>();
    impl.measure([](BruteForce& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
