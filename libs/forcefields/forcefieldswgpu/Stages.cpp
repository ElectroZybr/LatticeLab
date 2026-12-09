#include "Stages.hpp"

#include <array>
#include <filesystem>

namespace ForceFields::Wgpu {
namespace {

struct Params {
    glm::vec3 period;
    uint32_t rows;
    glm::vec3 inverse;
    uint32_t mobile;
    uint32_t capacity, otherRows, same, first;
    float epsilon, sigma, cutoff, pad;
};

}

Pairs::Pairs(const ForceFields::Pairs& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device)
    : model_(model), particles_(particles), kernel_(device, std::filesystem::path(FORCEFIELDS_SHADERS) / "Pairs.wgsl"),
      params_(device, sizeof(Params), "pairs/params") {}

void Pairs::record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) {
    if (!io.rows()) return;
    const auto& space = model_.space;
    const auto mine = io.read<Pos>();
    const auto force = io.read<Force>();
    const auto next = io.write<Force>();
    const size_t parts = particles_.parts().count();
    bool isFirst = true;
    for (size_t part = 0; part < parts; ++part) {
        if (particles_.rows(part) == 0) continue;
        const auto other = io.read<Pos>(part);
        const Params params{.period = glm::vec3(space.periodic()) * space.size(),
                            .rows = uint32_t(io.rows()),
                            .inverse = glm::vec3(space.periodic()) * space.inverseSize(),
                            .mobile = uint32_t(particles_.mobile(io.part())),
                            .capacity = uint32_t(mine.capacity()),
                            .otherRows = uint32_t(other.rows()),
                            .same = part == io.part(),
                            .first = isFirst ? 1u : 0u,
                            .epsilon = model_.potential.epsilon,
                            .sigma = model_.potential.sigma,
                            .cutoff = model_.potential.cutoff,
                            .pad = 0};
        const std::array bindings{
            Data::Wgpu::binding(0, mine), Data::Wgpu::binding(1, other), Data::Wgpu::binding(2, force),
            Data::Wgpu::binding(3, next),
            ::Wgpu::Binding{.binding = 4, .buffer = &params_.write(io.part() * parts + part, params)}};
        kernel_.record(commands, io.rows(), bindings, timer);
        isFirst = false;
    }
}

}
