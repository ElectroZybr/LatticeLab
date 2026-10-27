#pragma once

#include <cstring>
#include <span>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <transfer/Source.hpp>
#include <transfercpu/Storage.hpp>

/// Color and radius of spheres by kind (vec4: rgb, radius) as a Dataset in host memory,
/// the palette Spheres read. For now one record for every kind: `color` and `radius`,
/// published again by publish().
class Palette final {
public:
    explicit Palette(Transfer::StorageProviderAPI& host) : host_(host) { publish(); }

    glm::vec3 color{0.85f, 0.85f, 0.9f};
    float radius = 0.5f;

    void publish() {
        const glm::vec4 record(color, radius);
        auto write = host_.allocate({.bytes = sizeof(record), .alignment = alignof(glm::vec4), .schema = 1});
        std::memcpy(Transfer::Cpu::map(write).data(), &record, sizeof(record));
        source_.publish(std::move(write));
    }

    Transfer::Source& source() noexcept { return source_; }

private:
    Transfer::StorageProviderAPI& host_;
    Transfer::Source source_{Transfer::uniqueDataset()};
};
