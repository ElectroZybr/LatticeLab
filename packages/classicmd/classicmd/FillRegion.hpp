#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include <boundariescpu/Domain.hpp>
#include <lattice-tools/Exception.hpp>

#include "Atoms.hpp"

namespace ClassicMD {

/// Atoms at `positions` with `velocities`, spread evenly over the first `activeParts` (0 => all parts),
/// all mobile, unit mass, no force, element of row 0. Remaining parts are published empty (0 rows).
inline void place(Atoms& atoms, Transfer::DomainAPI& memory, std::span<const glm::vec3> positions,
                  std::span<const glm::vec3> velocities, size_t activeParts = 0) {
    auto& parts = atoms.parts();
    const size_t totalParts = parts.count();
    const size_t useParts = activeParts > 0 ? std::min(activeParts, totalParts) : totalParts;
    if (useParts == 0) throw Lattice::Exception<Atoms>("cannot place atoms with 0 parts");
    const size_t count = positions.size(), perPart = (count + useParts - 1) / useParts;
    if (perPart > parts.capacity())
        throw Lattice::Exception<Atoms>("{} atoms in {} active parts of {}", count, useParts, parts.capacity());
    for (size_t part = 0, first = 0; part < totalParts; ++part) {
        const size_t rows = (part < useParts) ? std::min(perPart, count - std::min(first, count)) : 0;
        first += rows;
        const size_t partFirst = first - rows;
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
                view.template column<Pos::X>()[i] = positions[partFirst + i].x;
                view.template column<Pos::Y>()[i] = positions[partFirst + i].y;
                view.template column<Pos::Z>()[i] = positions[partFirst + i].z;
            }
        });
        write.template operator()<Vel>([&](auto view) {
            for (size_t i = 0; i < rows; ++i) {
                view.template column<Vel::X>()[i] = velocities[partFirst + i].x;
                view.template column<Vel::Y>()[i] = velocities[partFirst + i].y;
                view.template column<Vel::Z>()[i] = velocities[partFirst + i].z;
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

using RemoteFieldReader =
    std::function<void(const Data::FieldSchema& schema, const Transfer::Snapshot& snap, std::span<std::byte> dst)>;

/// Redistributes all atoms (Pos, Vel, Force, InvMass, DataId, preserving mobile-first order) evenly
/// across `targetParts` and clears inactive parts to 0 rows. Returns true if parts changed.
inline bool rebalanceParts(Atoms& atoms, Transfer::DomainAPI& hostMemory, std::span<const uint32_t> targetParts,
                           const RemoteFieldReader& readRemote = {}) {
    auto& parts = atoms.parts();
    const size_t totalParts = parts.count();
    std::vector<uint32_t> target;
    target.reserve(targetParts.size());
    for (const uint32_t p : targetParts)
        if (p < totalParts) target.push_back(p);
    std::ranges::sort(target);
    target.erase(std::ranges::unique(target).begin(), target.end());
    if (target.empty()) return false;

    std::vector<uint32_t> current;
    size_t totalAtoms = 0;
    for (uint32_t p = 0; p < totalParts; ++p) {
        const size_t r = atoms.rows(p);
        totalAtoms += r;
        if (r > 0) current.push_back(p);
    }
    if (current == target || totalAtoms == 0) return false;

    struct SavedAtoms {
        std::vector<glm::vec3> pos, vel, force;
        std::vector<float> invMass;
        std::vector<uint32_t> dataId;

        void reserve(size_t n) {
            pos.reserve(n);
            vel.reserve(n);
            force.reserve(n);
            invMass.reserve(n);
            dataId.reserve(n);
        }
    };

    SavedAtoms mobileAtoms, immobileAtoms;
    mobileAtoms.reserve(totalAtoms);
    immobileAtoms.reserve(totalAtoms);

    const Transfer::DomainId hostDomain = hostMemory.provider().domain();
    const auto openColumns = [&](Data::Table::FieldId fieldId, size_t part, const Transfer::Snapshot& snap,
                                 std::optional<Transfer::ReadLease>& lease,
                                 std::vector<std::byte>& scratch) -> Data::ColumnsView<const std::byte> {
        const auto& schema = parts.schema(fieldId);
        if (snap.domain() == hostDomain) {
            lease.emplace(snap.read());
            return Data::Cpu::columns(*lease, schema);
        }
        if (!readRemote)
            throw Lattice::Exception<Atoms>("cannot rebalance remote field '{}' from domain {}", parts.name(fieldId),
                                            snap.domain().value);
        scratch.resize(schema.bytes());
        readRemote(schema, snap, std::span(scratch.data(), schema.header()));
        Data::ColumnsView<std::byte> view(scratch, schema);
        view.setRows(atoms.rows(part));
        return Data::ColumnsView<const std::byte>(scratch, schema);
    };

    const auto posId = parts.id<Pos>();
    const auto velId = parts.id<Vel>();
    const auto forceId = parts.id<Force>();
    const auto invMassId = parts.id<InvMass>();
    const auto dataIdField = parts.id<DataId>();

    for (const uint32_t p : current) {
        const size_t n = atoms.rows(p);
        const size_t mob = atoms.mobile(p);

        auto readLatest = [&](Data::Table::FieldId fid) {
            auto snap = parts.field(fid, p).source().latest();
            if (!snap) throw Lattice::Exception<Atoms>("missing snapshot during rebalance");
            return *snap;
        };

        std::optional<Transfer::ReadLease> pLease, vLease, fLease, mLease, dLease;
        std::vector<std::byte> pScratch, vScratch, fScratch, mScratch, dScratch;
        const auto pv = openColumns(posId, p, readLatest(posId), pLease, pScratch);
        const auto vv = openColumns(velId, p, readLatest(velId), vLease, vScratch);
        const auto fv = openColumns(forceId, p, readLatest(forceId), fLease, fScratch);
        const auto mv = openColumns(invMassId, p, readLatest(invMassId), mLease, mScratch);
        const auto dv = openColumns(dataIdField, p, readLatest(dataIdField), dLease, dScratch);

        const auto px = pv.column<float>(0), py = pv.column<float>(1), pz = pv.column<float>(2);
        const auto vx = vv.column<float>(0), vy = vv.column<float>(1), vz = vv.column<float>(2);
        const auto fx = fv.column<float>(0), fy = fv.column<float>(1), fz = fv.column<float>(2);
        const auto mass = mv.column<float>(0);
        const auto did = dv.column<uint32_t>(0);

        auto appendRow = [&](SavedAtoms& dst, size_t r) {
            dst.pos.emplace_back(px[r], py[r], pz[r]);
            dst.vel.emplace_back(vx[r], vy[r], vz[r]);
            dst.force.emplace_back(fx[r], fy[r], fz[r]);
            dst.invMass.push_back(mass[r]);
            dst.dataId.push_back(did[r]);
        };
        for (size_t r = 0; r < mob; ++r) appendRow(mobileAtoms, r);
        for (size_t r = mob; r < n; ++r) appendRow(immobileAtoms, r);
    }

    const size_t k = target.size();
    const size_t mobBase = mobileAtoms.pos.size() / k, mobRem = mobileAtoms.pos.size() % k;
    const size_t immBase = immobileAtoms.pos.size() / k, immRem = immobileAtoms.pos.size() % k;
    size_t mobCursor = 0, immCursor = 0;

    std::vector<size_t> partMobCount(totalParts, 0), partMobStart(totalParts, 0);
    std::vector<size_t> partImmCount(totalParts, 0), partImmStart(totalParts, 0);
    for (size_t i = 0; i < k; ++i) {
        const uint32_t p = target[i];
        partMobStart[p] = mobCursor;
        partMobCount[p] = mobBase + (i < mobRem ? 1u : 0u);
        mobCursor += partMobCount[p];

        partImmStart[p] = immCursor;
        partImmCount[p] = immBase + (i < immRem ? 1u : 0u);
        immCursor += partImmCount[p];

        const size_t partRows = partMobCount[p] + partImmCount[p];
        if (partRows > parts.capacity())
            throw Lattice::Exception<Atoms>("rebalanced part {} needs {} rows, capacity {}", p, partRows,
                                            parts.capacity());
    }

    for (uint32_t p = 0; p < totalParts; ++p) {
        const size_t mCount = partMobCount[p], mStart = partMobStart[p];
        const size_t iCount = partImmCount[p], iStart = partImmStart[p];
        const size_t rows = mCount + iCount;
        atoms.setRows(p, rows, mCount);

        const auto write = [&]<class Field>(auto fill) {
            auto& versions = parts.field<Field>(p);
            auto lease = versions.write(hostMemory);
            if (!lease) throw Lattice::Exception<Atoms>("no free buffer during rebalance");
            fill(Data::Cpu::write<Field>(*lease, rows));
            versions.publish(std::move(*lease));
        };

        write.template operator()<Pos>([&](auto view) {
            for (size_t idx = 0; idx < mCount; ++idx) {
                view.template column<Pos::X>()[idx] = mobileAtoms.pos[mStart + idx].x;
                view.template column<Pos::Y>()[idx] = mobileAtoms.pos[mStart + idx].y;
                view.template column<Pos::Z>()[idx] = mobileAtoms.pos[mStart + idx].z;
            }
            for (size_t idx = 0; idx < iCount; ++idx) {
                view.template column<Pos::X>()[mCount + idx] = immobileAtoms.pos[iStart + idx].x;
                view.template column<Pos::Y>()[mCount + idx] = immobileAtoms.pos[iStart + idx].y;
                view.template column<Pos::Z>()[mCount + idx] = immobileAtoms.pos[iStart + idx].z;
            }
        });
        write.template operator()<Vel>([&](auto view) {
            for (size_t idx = 0; idx < mCount; ++idx) {
                view.template column<Vel::X>()[idx] = mobileAtoms.vel[mStart + idx].x;
                view.template column<Vel::Y>()[idx] = mobileAtoms.vel[mStart + idx].y;
                view.template column<Vel::Z>()[idx] = mobileAtoms.vel[mStart + idx].z;
            }
            for (size_t idx = 0; idx < iCount; ++idx) {
                view.template column<Vel::X>()[mCount + idx] = immobileAtoms.vel[iStart + idx].x;
                view.template column<Vel::Y>()[mCount + idx] = immobileAtoms.vel[iStart + idx].y;
                view.template column<Vel::Z>()[mCount + idx] = immobileAtoms.vel[iStart + idx].z;
            }
        });
        write.template operator()<Force>([&](auto view) {
            for (size_t idx = 0; idx < mCount; ++idx) {
                view.template column<Force::X>()[idx] = mobileAtoms.force[mStart + idx].x;
                view.template column<Force::Y>()[idx] = mobileAtoms.force[mStart + idx].y;
                view.template column<Force::Z>()[idx] = mobileAtoms.force[mStart + idx].z;
            }
            for (size_t idx = 0; idx < iCount; ++idx) {
                view.template column<Force::X>()[mCount + idx] = immobileAtoms.force[iStart + idx].x;
                view.template column<Force::Y>()[mCount + idx] = immobileAtoms.force[iStart + idx].y;
                view.template column<Force::Z>()[mCount + idx] = immobileAtoms.force[iStart + idx].z;
            }
        });
        write.template operator()<InvMass>([&](auto view) {
            for (size_t idx = 0; idx < mCount; ++idx)
                view.template column<InvMass>()[idx] = mobileAtoms.invMass[mStart + idx];
            for (size_t idx = 0; idx < iCount; ++idx)
                view.template column<InvMass>()[mCount + idx] = immobileAtoms.invMass[iStart + idx];
        });
        write.template operator()<DataId>([&](auto view) {
            for (size_t idx = 0; idx < mCount; ++idx)
                view.template column<DataId>()[idx] = mobileAtoms.dataId[mStart + idx];
            for (size_t idx = 0; idx < iCount; ++idx)
                view.template column<DataId>()[mCount + idx] = immobileAtoms.dataId[iStart + idx];
        });
    }
    return true;
}

/// `count` atoms at random places of the region at least `margin` from its walls and
/// `spacing` from each other (0 — no check; pair forces blow up atoms placed too close),
/// with random velocities up to `speed`.
inline void fillRegion(Atoms& atoms, Transfer::DomainAPI& memory, const Boundaries::Cpu::Domain& domain, size_t count,
                       float margin, float speed, float spacing = 0.0f, uint32_t seed = 1, size_t activeParts = 0) {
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
    place(atoms, memory, positions, velocities, activeParts);
}

}
