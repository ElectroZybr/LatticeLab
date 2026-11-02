#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include <boundariescpu/Domain.hpp>
#include <lattice-tools/Exception.hpp>

#include "Atoms.hpp"

namespace ClassicMD {

/// Atoms at `positions` with `velocities`, spread evenly over the parts in order: all mobile,
/// unit mass, no force, the element of row 0. New versions of every field in `memory`.
inline void place(Atoms& atoms, Transfer::DomainAPI& memory, std::span<const glm::vec3> positions,
                  std::span<const glm::vec3> velocities) {
    auto& parts = atoms.parts();
    const size_t count = positions.size(), perPart = (count + parts.count() - 1) / parts.count();
    if (perPart > parts.capacity())
        throw Lattice::Exception<Atoms>("{} atoms in {} parts of {}", count, parts.count(), parts.capacity());
    for (size_t part = 0, first = 0; part < parts.count(); ++part, first += perPart) {
        const size_t rows = std::min(perPart, count - std::min(first, count));
        atoms.setRows(part, rows, rows);
        const auto write = [&]<class Field>(auto fill) {
            auto& versions = parts.field<Field>(part);
            auto lease = versions.write(memory);
            if (!lease) throw Lattice::Exception<Atoms>("no free buffer for a new version of the atoms");
            fill(Data::Cpu::write<Field>(*lease, rows));
            versions.publish(std::move(*lease));
        };
        write.template operator()<Pos>([&](auto view) {
            for (size_t i = 0; i < rows; ++i) {
                view.template column<Pos::X>()[i] = positions[first + i].x;
                view.template column<Pos::Y>()[i] = positions[first + i].y;
                view.template column<Pos::Z>()[i] = positions[first + i].z;
            }
        });
        write.template operator()<Vel>([&](auto view) {
            for (size_t i = 0; i < rows; ++i) {
                view.template column<Vel::X>()[i] = velocities[first + i].x;
                view.template column<Vel::Y>()[i] = velocities[first + i].y;
                view.template column<Vel::Z>()[i] = velocities[first + i].z;
            }
        });
        write.template operator()<Force>([&](auto view) {
            std::ranges::fill(view.template column<Force::X>(), 0.0f);
            std::ranges::fill(view.template column<Force::Y>(), 0.0f);
            std::ranges::fill(view.template column<Force::Z>(), 0.0f);
        });
        write.template operator()<InvMass>([](auto view) { std::ranges::fill(view.template column<InvMass>(), 1.0f); });
        write.template operator()<DataId>([](auto view) { std::ranges::fill(view.template column<DataId>(), 0u); });
    }
}

/// `count` atoms at random places of the region at least `margin` from its walls and
/// `spacing` from each other (0 — no check; pair forces blow up atoms placed too close),
/// with random velocities up to `speed`.
inline void fillRegion(Atoms& atoms, Transfer::DomainAPI& memory, const Boundaries::Cpu::Domain& domain, size_t count,
                       float margin, float speed, float spacing = 0.0f, uint32_t seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f), velocity(-speed, speed);
    const auto& space = domain.space();
    std::vector<glm::vec3> positions, velocities;
    const auto crowded = [&](glm::vec3 p) {
        return std::ranges::any_of(positions, [&](glm::vec3 other) {
            const glm::vec3 d = space.minimumImage(p - other);
            return glm::dot(d, d) < spacing * spacing;
        });
    };
    for (size_t tries = 0; positions.size() < count && tries < count * 100; ++tries) {
        const glm::vec3 p = space.origin() + glm::vec3(unit(random), unit(random), unit(random)) * space.size();
        if (domain.geometry().distance(p) < margin) continue;
        if (spacing > 0.0f && crowded(p)) continue;
        positions.push_back(p);
        velocities.push_back({velocity(random), velocity(random), velocity(random)});
    }
    place(atoms, memory, positions, velocities);
}

}
