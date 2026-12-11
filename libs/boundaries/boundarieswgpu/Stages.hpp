#pragma once

#include <memory>

#include <boundariescpu/Stages.hpp>
#include <geometrywgpu/GpuGeometry.hpp>
#include <parallelwgpu/Kernel.hpp>
#include <wgpu/Kernel.hpp>

namespace Boundaries::Wgpu {

class Wrap final : public Parallel::Wgpu::KernelAPI {
public:
    Wrap(const Boundaries::Wrap& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Boundaries::Wrap& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

/// Поверхности домена на устройстве: программа геометрии и материал закона стенок; следуют
/// версии домена и закону. Обновляются при записи команд — на потоке владельца GPU.
class Surfaces {
public:
    Surfaces(const Cpu::WallLaws& laws, ::Wgpu::Device& device);
    void refresh();
    const Geometry::Wgpu::GpuGeometry& geometry() const noexcept { return *geometry_; }
    const ::Wgpu::Buffer& materials() const noexcept { return materials_; }
    float forceRange() const noexcept { return forceRange_; }

private:
    const Cpu::WallLaws& laws_;
    ::Wgpu::Device& device_;
    std::unique_ptr<Geometry::Wgpu::GpuGeometry> geometry_;
    ::Wgpu::Buffer materials_;
    uint64_t version_ = 0;
    Material material_{};
    float forceRange_ = 0.0f;
};

class WallConstraint final : public Parallel::Wgpu::KernelAPI {
public:
    WallConstraint(const Boundaries::WallConstraint& model, const ParticleDynamics::Particles& particles,
                   ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const ParticleDynamics::Particles& particles_;
    Surfaces surfaces_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

class WallForce final : public Parallel::Wgpu::KernelAPI {
public:
    WallForce(const Boundaries::WallForce& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const ParticleDynamics::Particles& particles_;
    Surfaces surfaces_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

}
