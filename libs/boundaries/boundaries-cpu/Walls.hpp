#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include <boundaries/Laws.hpp>
#include <boundaries/Signature.hpp>
#include <compute-cpu/Pass.hpp>
#include <geometry/Field.hpp>

namespace Boundaries::Cpu {

/**
 * The response of the geometry's surfaces: each surface has a material (its law and
 * parameters), the laws act in their stage of the step.
 *
 * Particles are processed in chunks: distances for the whole chunk in one pass, then
 * only particles close enough to a surface get normals and a law. A particle far
 * inside the region costs one distance evaluation per stage.
 */
class Walls final {
public:
    /// Material 0 is the default; every material index of the program must exist.
    explicit Walls(const Geometry::Field& geometry, std::vector<Material> materials = {Laws::Hard::make()});

    /// Force stage: add wall forces (Soft) to the force columns of the rows.
    void addForces(std::span<const float> x, std::span<const float> y, std::span<const float> z, std::span<float> fx,
                   std::span<float> fy, std::span<float> fz) const;

    /// Constrain stage: move the rows out of walls and reflect their velocities (Hard).
    struct Columns { std::span<float> x, y, z, vx, vy, vz; };
    void constrain(const Columns& rows) const;

    const std::vector<Material>& materials() const noexcept { return materials_; }
    const Geometry::Field& geometry() const noexcept { return geometry_; }

private:
    const Geometry::Field& geometry_;
    std::vector<Material> materials_;
    float forceRange_ = 0.0f;
};

void wallConstraintScalar(Compute::CpuPass& pass, Data::Cpu::Field<Pos>& pos, Data::Cpu::Field<Vel>& vel,
                          const Data::Cpu::Array<Geometry::Instruction>& code,
                          const Data::Cpu::Array<Material>& materials);

void wallForceScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& pos,
                     Compute::Sum<Data::Cpu::Field<Force>> force, const Data::Cpu::Array<Geometry::Instruction>& code,
                     const Data::Cpu::Array<Material>& materials);

} // namespace Boundaries::Cpu
