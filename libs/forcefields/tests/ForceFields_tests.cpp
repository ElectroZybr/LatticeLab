#include <lattice-test/Tests.hpp>
// The potential against its analytic form, and the pairs of a set against Newton's third law.
#include <cmath>
#include <random>
#include <vector>

#include <forcefieldscpu/Pairs.hpp>

namespace {

using ForceFields::LennardJones;

struct Set {
    std::vector<float> x, y, z, fx, fy, fz;
    explicit Set(size_t n) : x(n), y(n), z(n), fx(n), fy(n), fz(n) {}
    ForceFields::Cpu::Positions positions() const { return {x, y, z}; }
    ForceFields::Cpu::Forces forces() { return {fx, fy, fz}; }
};

TEST(ForceFields_lennardJonesForceIsMinusTheSlope, Lattice::Fixture) {
    const LennardJones lj{.epsilon = 1.5f, .sigma = 0.3f, .cutoff = 0.9f};
    for (const float r : {0.28f, 0.33f, 0.45f, 0.7f}) {
        const float h = 1e-3f * r;
        const float slope = (lj.pair((r + h) * (r + h)).energy - lj.pair((r - h) * (r - h)).energy) / (2.0f * h);
        const float force = lj.pair(r * r).forceOverR * r;
        REQUIRE((std::abs(force + slope) < 2e-2f * std::max(1.0f, std::abs(force))), "F = −dU/dr");
    }
    const float well = std::pow(2.0f, 1.0f / 6.0f) * lj.sigma;
    REQUIRE((std::abs(lj.pair(well * well).forceOverR) < 1e-3f), "no force at the bottom of the well");
    REQUIRE((std::abs(lj.pair(well * well).energy + lj.epsilon + lj.shift()) < 1e-4f), "the well is ε deep");
    REQUIRE((std::abs(lj.pair(0.8999f * 0.8999f).energy) < 1e-4f), "the energy goes to zero at the cutoff");
    REQUIRE((lj.pair(0.95f * 0.95f).energy == 0.0f && lj.pair(0.95f * 0.95f).forceOverR == 0.0f), "past the cutoff");
}

TEST(ForceFields_pairsPushEqualAndOpposite, Lattice::Fixture) {
    const LennardJones lj{.sigma = 0.2f, .cutoff = 0.6f};
    const Boundaries::Space space{glm::vec3(0.0f), glm::vec3(2.0f)};
    Set set(300);
    std::mt19937 random(3);
    std::uniform_real_distribution<float> unit(0.0f, 2.0f);
    for (size_t i = 0; i < 300; ++i) {
        set.x[i] = unit(random);
        set.y[i] = unit(random);
        set.z[i] = unit(random);
    }
    // Two halves on their own, as two threads would.
    const double energy = ForceFields::Cpu::addPairForces(lj, space, set.positions(), set.forces(), 0, 150) +
                          ForceFields::Cpu::addPairForces(lj, space, set.positions(), set.forces(), 150, 300);
    double total[3] = {}, scale = 0.0;
    for (size_t i = 0; i < 300; ++i) {
        total[0] += set.fx[i];
        total[1] += set.fy[i];
        total[2] += set.fz[i];
        scale += std::abs(set.fx[i]) + std::abs(set.fy[i]) + std::abs(set.fz[i]);
    }
    REQUIRE((std::abs(total[0]) + std::abs(total[1]) + std::abs(total[2]) < 1e-4 * scale), "the forces sum to zero");
    double pairs = 0.0;
    for (size_t i = 0; i < 300; ++i)
        for (size_t j = i + 1; j < 300; ++j) {
            const glm::vec3 d{set.x[i] - set.x[j], set.y[i] - set.y[j], set.z[i] - set.z[j]};
            pairs += lj.pair(glm::dot(d, d)).energy;
        }
    REQUIRE((std::abs(energy - pairs) < 1e-3 * std::max(1.0, std::abs(pairs))), "each pair is counted once");
}

TEST(ForceFields_periodicPairsMeetAcrossTheBox, Lattice::Fixture) {
    const LennardJones lj{.sigma = 0.2f, .cutoff = 0.6f};
    Set set(2);
    set.x = {0.05f, 1.95f};
    ForceFields::Cpu::addPairForces(lj, {glm::vec3(0.0f), glm::vec3(2.0f), glm::bvec3(true, false, false)},
                                    set.positions(), set.forces(), 0, 2);
    REQUIRE((set.fx[0] > 0.0f && set.fx[1] < 0.0f), "0.1 apart through the seam: pushed apart across it");
    Set closed(2);
    closed.x = {0.05f, 1.95f};
    ForceFields::Cpu::addPairForces(lj, {glm::vec3(0.0f), glm::vec3(2.0f)}, closed.positions(), closed.forces(), 0, 2);
    REQUIRE((closed.fx[0] == 0.0f), "without the period they are too far apart");
}

}
