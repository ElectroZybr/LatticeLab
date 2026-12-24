#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace ParticleDynamics {

/// Независимый от движка и раскладки `Data::Table` пакет частиц (выход генераторов сцен).
struct ParticleBatch {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> velocities;
    std::vector<uint32_t> dataIds;

    size_t size() const noexcept { return positions.size(); }
    bool empty() const noexcept { return positions.empty(); }

    void append(const ParticleBatch& other) {
        const size_t n = other.positions.size();
        positions.insert(positions.end(), other.positions.begin(), other.positions.end());
        if (other.velocities.size() == n)
            velocities.insert(velocities.end(), other.velocities.begin(), other.velocities.end());
        else
            velocities.resize(positions.size(), glm::vec3(0.0f));
        if (other.dataIds.size() == n)
            dataIds.insert(dataIds.end(), other.dataIds.begin(), other.dataIds.end());
        else
            dataIds.resize(positions.size(), 0u);
    }
};

/// Контракт приёмника частиц в симуляции: позволяет внешним генераторам наполнять, дополнять и
/// очищать состояние без зависимости от конкретного пакета симуляции (`ClassicMD`, `SPH`, `DEM`, ...).
struct ParticleSinkAPI {
    virtual ~ParticleSinkAPI() = default;
    virtual size_t particleCount() const noexcept = 0;
    virtual std::optional<uint32_t> resolveElement(std::string_view name) const = 0;
    virtual void clearParticles() = 0;
    virtual void replaceParticles(ParticleBatch batch) = 0;
    virtual void appendParticles(ParticleBatch batch) = 0;
};

} // namespace ParticleDynamics
