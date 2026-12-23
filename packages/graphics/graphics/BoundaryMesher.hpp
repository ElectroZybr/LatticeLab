#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <geometry/Program.hpp>
#include <geometry/ShapeSource.hpp>
#include <geometry/Space.hpp>
#include "GpuMesh.hpp"

class ImplicitSurface;

/// Builds a CSG/SDF expression into a mesh and its geometric frame. Ordinary CSG uses analytic
/// surfaces and topological curves through Open CASCADE; SmoothUnion keeps its implicit formula. No silhouettes
/// or artificial parameter seams are generated. update() rebuilds only after a new expression or resolution.
class BoundaryMesher {
public:
    BoundaryMesher(const Geometry::ShapeSourceAPI* source, GpuMesh&, uint32_t resolution = 128);
    ~BoundaryMesher();
    void set(const Geometry::Space&, Geometry::Program);
    bool update();
    void build();

    /// Relative tessellation accuracy: curve/surface deflection <= longest side of Space / resolution².
    /// Implicit-only surfaces use this many cells along that side.
    uint32_t resolution;

private:
    const Geometry::ShapeSourceAPI* source_;
    GpuMesh& mesh_;
    uint64_t sourceVersion_ = 0;
    std::optional<Geometry::Space> space_;
    Geometry::Program program_;
    std::unique_ptr<ImplicitSurface> implicit_;
    uint64_t version_ = 0, builtVersion_ = ~0ull;
    uint32_t builtResolution_ = 0;
};
