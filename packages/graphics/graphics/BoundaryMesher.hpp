#pragma once

#include <memory>
#include <optional>
#include <geometry/Program.hpp>
#include <geometry/Space.hpp>
#include <transfer/Input.hpp>
#include "GpuMesh.hpp"

class ImplicitSurface;

/// Builds a published CSG/SDF expression into a mesh and its geometric frame. Ordinary CSG uses analytic
/// surfaces and topological curves through Open CASCADE; SmoothUnion keeps its implicit formula. No silhouettes
/// or artificial parameter seams are generated. update() rebuilds only after a new expression or resolution.
class BoundaryMesher {
public:
    BoundaryMesher(Transfer::Input*, GpuMesh&, uint32_t resolution = 128);
    ~BoundaryMesher();
    void set(const Geometry::Space&, Geometry::Program);
    bool update();
    void build();

    /// Relative tessellation accuracy: curve/surface deflection <= longest side of Space / resolution².
    /// Implicit-only surfaces use this many cells along that side.
    uint32_t resolution;

private:
    Transfer::Input* input_;
    GpuMesh& mesh_;
    std::optional<Transfer::Stamp> arrived_;
    std::optional<Geometry::Space> space_;
    Geometry::Program program_;
    std::unique_ptr<ImplicitSurface> implicit_;
    uint64_t version_ = 0, builtVersion_ = ~0ull;
    uint32_t builtResolution_ = 0;
};
