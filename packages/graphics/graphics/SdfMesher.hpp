#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <optional>

#include <boundaries/BoundarySource.hpp>
#include <boundarieswgpu/GpuGeometry.hpp>
#include <transfer/Input.hpp>
#include <wgpu/Resources.hpp>

#include "DualContour.hpp"
#include "GpuMesh.hpp"

/// The generator of a mesh from an SDF: the surface of a geometry program written into a GpuMesh, built on the GPU by
/// dual contouring over the box of its space — bricks of 8³ cells, only those the surface may cross are sampled; with
/// tangent edges between the faces of the program. The SDF comes from set() or from an input of published blocks
/// (Boundaries::Published) in host memory. update() takes a new version of the input and rebuilds when the SDF or the
/// resolution changed; without an SDF the mesh is empty. The mesh is only data: how it is drawn is not the
/// generator's.
class SdfMesher final {
public:
    static constexpr uint32_t Brick = 8;

    SdfMesher(Wgpu::Device& device, Transfer::Input* boundaries, GpuMesh& mesh, uint32_t resolution = 128);
    ~SdfMesher();

    void set(const Boundaries::Space& space, Boundaries::Program program);
    bool update();
    void build();

    /// Cells along the longest side of the space.
    uint32_t resolution;

    SurfaceGrid grid() const noexcept { return grid_; }

    uint32_t activeBricks() const noexcept { return activeBricks_; }

    uint32_t vertexCount() const noexcept { return vertexCount_; }

    GpuMesh& mesh() const noexcept { return mesh_; }

private:
    struct Pipelines;
    void prepare(const Boundaries::Wgpu::GpuGeometry& geometry, const Boundaries::Space& space);
    bool run(const Boundaries::Wgpu::GpuGeometry& geometry);

    Transfer::Input* input_;
    GpuMesh& mesh_;
    std::optional<Transfer::Stamp> arrived_;
    Wgpu::Device& device_;
    std::optional<Boundaries::Space> space_;
    std::unique_ptr<Boundaries::Wgpu::GpuGeometry> geometry_;
    uint64_t version_ = 0;
    Wgpu::BindingLayout layout_;
    Wgpu::Buffer params_, counters_;
    std::vector<Boundaries::Op> structure_;
    std::unique_ptr<Pipelines> pipelines_;
    std::unique_ptr<Wgpu::Buffer> slotOf_, brickOf_, slotData_;
    std::unique_ptr<Wgpu::BindingSet> set_;
    SurfaceGrid grid_{};
    glm::uvec3 bricks_{0u};
    std::array<uint32_t, 4> capacity_{};
    uint64_t builtVersion_ = ~0ull;
    uint32_t builtResolution_ = 0;
    uint32_t activeBricks_ = 0, vertexCount_ = 0;
};
