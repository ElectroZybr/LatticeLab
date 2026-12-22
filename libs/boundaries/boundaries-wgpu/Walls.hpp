#pragma once

#include <cstdint>
#include <filesystem>

#include <boundaries/Laws.hpp>
#include <boundaries/Signature.hpp>
#include <compute-wgpu/Pass.hpp>
#include <geometrywgpu/GeometrySource.hpp>
#include <wgpu/ShaderFile.hpp>

namespace Boundaries::Wgpu {

inline const ::Wgpu::ShaderSpec kWallConstraintShader{
    .workgroupSize = 64,
    .constants = {{"LAW_HARD", Laws::Hard::id}},
    .sourceGenerator =
        [] {
            return ::Geometry::Wgpu::geometrySource() +
                   ::Wgpu::readShader(std::filesystem::path(BOUNDARIES_SHADERS) / "FieldConstrain.wgsl");
        },
    .customKey = "boundaries/FieldConstrain.wgsl",
};

inline const ::Wgpu::ShaderSpec kWallForceShader{
    .workgroupSize = 64,
    .constants = {{"LAW_SOFT", Laws::Soft::id}},
    .sourceGenerator =
        [] {
            return ::Geometry::Wgpu::geometrySource() +
                   ::Wgpu::readShader(std::filesystem::path(BOUNDARIES_SHADERS) / "FieldForces.wgsl");
        },
    .customKey = "boundaries/FieldForces.wgsl",
};

inline void wallConstraint(Compute::WgpuPass& pass, Data::Wgpu::Field<Pos>& pos, Data::Wgpu::Field<Vel>& vel,
                           const Data::Wgpu::Array<Geometry::Instruction>& code,
                           const Data::Wgpu::Array<Material>& materials) {
    struct Params { uint32_t rows, capacity, passes, _pad; };
    pass.dispatch(kWallConstraintShader, pass.rows(), code, materials, pos, vel,
                  Params{uint32_t(pass.rows()), uint32_t(pos.capacity()), uint32_t(Laws::Hard::ProjectionPasses), 0});
}

inline void wallForce(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& pos,
                      Compute::Sum<Data::Wgpu::Field<Force>> force,
                      const Data::Wgpu::Array<Geometry::Instruction>& code,
                      const Data::Wgpu::Array<Material>& materials) {
    pass.dispatch(kWallForceShader, pass.rows(), code, materials, pos, force, pass.partInfo(pos));
}

} // namespace Boundaries::Wgpu
