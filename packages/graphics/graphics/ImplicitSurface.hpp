#pragma once

#include <array>
#include <memory>
#include <vector>
#include <boundaries/Space.hpp>
#include <boundarieswgpu/GpuGeometry.hpp>
#include "GpuMesh.hpp"

// Internal numerical surface for expressions containing SmoothUnion. It emits triangles only; the frame is
// constructed from the formula by Brep, never inferred from cell labels or the camera.
class ImplicitSurface {
public:
    static constexpr uint32_t Brick = 8;
    ImplicitSurface(Wgpu::Device&, GpuMesh&);
    ~ImplicitSurface();
    void build(const Boundaries::Space&, Boundaries::Program, uint32_t resolution);

private:
    struct Pipelines;
    void prepare(const Boundaries::Wgpu::GpuGeometry&, const Boundaries::Space&, uint32_t resolution);
    void bind(const Boundaries::Wgpu::GpuGeometry&);
    void dispatch();
    bool run(const Boundaries::Wgpu::GpuGeometry&);
    GpuMesh& mesh_;
    Wgpu::Device& device_;
    Wgpu::BindingLayout layout_;
    Wgpu::Buffer params_, counters_;
    std::vector<Boundaries::Op> structure_;
    std::unique_ptr<Pipelines> pipelines_;
    std::unique_ptr<Wgpu::Buffer> slotOf_, brickOf_, slotData_;
    std::unique_ptr<Wgpu::BindingSet> set_;
    glm::vec3 origin_{};
    float cell_ = 0;
    glm::uvec3 bricks_{0u};
    std::array<uint32_t, 3> capacity_{};
};
