#pragma once

#include <array>
#include <memory>
#include <vector>
#include <geometry/Space.hpp>
#include <geometrywgpu/GpuGeometry.hpp>
#include "GpuMesh.hpp"

// Internal numerical surface for expressions containing SmoothUnion. It emits triangles only; the frame is
// constructed from the formula by Brep, never inferred from cell labels or the camera.
class ImplicitSurface {
public:
    static constexpr uint32_t Brick = 8;
    ImplicitSurface(Wgpu::Device&, GpuMesh&);
    ~ImplicitSurface();
    void build(const Geometry::Space&, Geometry::Program, uint32_t resolution);

private:
    struct Pipelines;
    void prepare(const Geometry::Wgpu::GpuGeometry&, const Geometry::Space&, uint32_t resolution);
    void bind(const Geometry::Wgpu::GpuGeometry&);
    void dispatch();
    bool run(const Geometry::Wgpu::GpuGeometry&);
    GpuMesh& mesh_;
    Wgpu::Device& device_;
    Wgpu::BindingLayout layout_;
    Wgpu::Buffer params_, counters_;
    std::vector<Geometry::Op> structure_;
    std::unique_ptr<Pipelines> pipelines_;
    std::unique_ptr<Wgpu::Buffer> slotOf_, brickOf_, slotData_;
    std::unique_ptr<Wgpu::BindingSet> set_;
    glm::vec3 origin_{};
    float cell_ = 0;
    glm::uvec3 bricks_{0u};
    std::array<uint32_t, 3> capacity_{};
};
