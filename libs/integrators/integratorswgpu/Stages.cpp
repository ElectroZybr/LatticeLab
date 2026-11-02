#include "Stages.hpp"

#include <filesystem>

#include <wgpu/Resources.hpp>

namespace Integrators::Wgpu {
namespace {

using Data::Wgpu::binding;
using Parallel::Wgpu::PartIo;

/// Шейдер половины и его привязки — в порядке шейдера, параметры последними.
template<class Model>
struct Shader;
template<>
struct Shader<Integrators::VerletPredict> {
    static constexpr const char* file = "VerletPredict.wgsl";
    static std::vector<::Wgpu::Binding> bindings(const PartIo& io) {
        return {binding(0, io.read<Pos>()),     binding(1, io.read<Vel>()),  binding(2, io.read<Force>()),
                binding(3, io.read<InvMass>()), binding(4, io.write<Pos>()), binding(5, io.write<Force>())};
    }
};
template<>
struct Shader<Integrators::VerletCorrect> {
    static constexpr const char* file = "VerletCorrect.wgsl";
    static std::vector<::Wgpu::Binding> bindings(const PartIo& io) {
        return {binding(0, io.read<Vel>()), binding(1, io.read<Force>()), binding(2, io.read<PrevForce>()),
                binding(3, io.read<InvMass>()), binding(4, io.write<Vel>())};
    }
};
template<>
struct Shader<Integrators::KdkKickDrift> {
    static constexpr const char* file = "KdkKickDrift.wgsl";
    static std::vector<::Wgpu::Binding> bindings(const PartIo& io) {
        return {binding(0, io.read<Pos>()),     binding(1, io.read<Vel>()),  binding(2, io.read<Force>()),
                binding(3, io.read<InvMass>()), binding(4, io.write<Pos>()), binding(5, io.write<Vel>()),
                binding(6, io.write<Force>())};
    }
};
template<>
struct Shader<Integrators::KdkKick> {
    static constexpr const char* file = "KdkKick.wgsl";
    static std::vector<::Wgpu::Binding> bindings(const PartIo& io) {
        return {binding(0, io.read<Vel>()), binding(1, io.read<Force>()), binding(2, io.read<InvMass>()),
                binding(3, io.write<Vel>())};
    }
};

struct Params {
    uint32_t rows, mobile, capacity;
    float dt;
};

}

template<class Model>
Half<Model>::Half(const Model& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device)
    : model_(model), particles_(particles),
      kernel_(device, std::filesystem::path(INTEGRATORS_SHADERS) / Shader<Model>::file),
      params_(device, sizeof(Params), "integrators/params") {}

template<class Model>
Half<Model>::~Half() = default;

template<class Model>
void Half<Model>::record(::Wgpu::CommandList& commands, const PartIo& io) {
    if (!io.rows()) return;
    const Params params{.rows = uint32_t(io.rows()),
                        .mobile = uint32_t(particles_.mobile(io.part())),
                        .capacity = uint32_t(io.read<InvMass>().capacity()),
                        .dt = model_.step.dt};
    auto bindings = Shader<Model>::bindings(io);
    bindings.push_back({.binding = uint32_t(bindings.size()), .buffer = &params_.write(io.part(), params)});
    kernel_.record(commands, io.rows(), bindings, timer);
}

template class Half<Integrators::VerletPredict>;
template class Half<Integrators::VerletCorrect>;
template class Half<Integrators::KdkKickDrift>;
template class Half<Integrators::KdkKick>;

}
