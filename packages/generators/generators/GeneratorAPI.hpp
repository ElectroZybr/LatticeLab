#pragma once

#include <geometry/ShapeSource.hpp>
#include <particledynamics/ParticleSink.hpp>

namespace Generators {

/// Контракт одного генератора частиц (ребёнка узла `Generators`): строит `ParticleBatch`.
struct GeneratorAPI {
    virtual ~GeneratorAPI() = default;
    virtual bool enabled() const noexcept = 0;
    virtual ParticleDynamics::ParticleBatch build(const Geometry::ShapeSnapshot* vessel,
                                                  const ParticleDynamics::ParticleSinkAPI& sink) const = 0;
};

} // namespace Generators
