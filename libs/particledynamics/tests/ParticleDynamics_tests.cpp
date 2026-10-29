#include <lattice-test/Tests.hpp>
// Plain particle storage: no runtime in this executable.
#include <iostream>
#include <type_traits>
#include <particledynamics/ParticleStorage.hpp>

using namespace ParticleDynamics;
static_assert(std::is_default_constructible_v<ParticleStorage>);

namespace {

TEST(ParticleDynamics_storageKeepsMobileParticlesFirst, Lattice::Fixture) {
    ParticleStorage storage;
    REQUIRE((storage.empty() && storage.columns() == 10), "default columns");
    const size_t fixed = storage.add({1, 0, 0}, {0, 0, 0}, true);
    const size_t mobile = storage.add({2, 0, 0}, {1, 0, 0});
    REQUIRE((storage.size() == 2 && storage.mobileCount() == 1), "counts");
    REQUIRE((mobile == 0 && storage.get<Pos>(0).x == 2.0f), "mobile particle is first");
    REQUIRE((storage.isFixed(1) && storage.get<Pos>(1).x == 1.0f), "fixed particle is last");
    (void)fixed;

    storage.setFixed(0, true);
    REQUIRE((storage.mobileCount() == 0 && storage.isFixed(0)), "set fixed");
    storage.setFixed(0, false);
    REQUIRE((storage.mobileCount() == 1), "set mobile");

    storage.remove(0);
    REQUIRE((storage.size() == 1 && storage.mobileCount() == 0 && storage.get<Pos>(0).x == 1.0f), "remove");
}
}
