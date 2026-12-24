#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <geometry/Field.hpp>
#include <geometry/Space.hpp>
#include <glm/glm.hpp>
#include <lattice-tools/Exception.hpp>
#include <particledynamics/ParticleSink.hpp>

namespace Generators {

inline constexpr size_t kMaxGeneratedAtoms = 10'000'000;

enum class LatticeKind : uint8_t { Sc, Bcc, Fcc };

inline constexpr const char* LatticeKindNames[] = {"sc", "bcc", "fcc"};

inline std::optional<LatticeKind> parseLatticeKind(std::string_view name) noexcept {
    if (name == "sc") return LatticeKind::Sc;
    if (name == "bcc") return LatticeKind::Bcc;
    if (name == "fcc") return LatticeKind::Fcc;
    return std::nullopt;
}

struct RandomSpec {
    size_t count = 1000;
    float margin = 0.5f;
    float speed = 1.0f;
    glm::vec3 drift{0.0f};
    float spacing = 2.0f;
    uint32_t seed = 1;
    uint32_t dataId = 0;
};

struct LatticeSpec {
    LatticeKind kind = LatticeKind::Fcc;
    float spacing = 5.0f;
    float margin = 0.5f;
    float speed = 1.0f;
    glm::vec3 drift{0.0f};
    uint32_t seed = 1;
    uint32_t dataId = 0;
};

namespace detail {

struct CellKey {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    bool operator==(const CellKey&) const = default;
};

struct CellKeyHash {
    size_t operator()(const CellKey& k) const noexcept {
        return (static_cast<size_t>(static_cast<uint32_t>(k.x)) * 73856093ull) ^
               (static_cast<size_t>(static_cast<uint32_t>(k.y)) * 19349663ull) ^
               (static_cast<size_t>(static_cast<uint32_t>(k.z)) * 83492791ull);
    }
};

inline void assignVelocities(ParticleDynamics::ParticleBatch& batch, float speed, glm::vec3 drift, uint32_t seed) {
    const size_t n = batch.positions.size();
    batch.velocities.resize(n, drift);
    if (n == 0 || speed <= 0.0f) return;
    std::mt19937 rng(seed ^ 0x9e3779b9u);
    std::uniform_real_distribution<float> dist(-speed, speed);
    glm::dvec3 sum{0.0};
    for (size_t i = 0; i < n; ++i) {
        const glm::vec3 v{dist(rng), dist(rng), dist(rng)};
        batch.velocities[i] = v;
        sum += glm::dvec3(v);
    }
    const glm::vec3 mean = n > 1 ? glm::vec3(sum / double(n)) : glm::vec3(0.0f);
    for (auto& v : batch.velocities) v = (v - mean) + drift;
}

inline int32_t wrapCell(int32_t c, int32_t count) noexcept {
    const int32_t r = c % count;
    return r < 0 ? r + count : r;
}

} // namespace detail

/// Заполнение области `field` случайными точками за `O(N)` (пространственная хеш-сетка для `spacing > 0`).
inline ParticleDynamics::ParticleBatch generateRandom(const Geometry::Space& space, const Geometry::Field& field,
                                                      const RandomSpec& spec,
                                                      const Geometry::Field* vesselClip = nullptr,
                                                      const Geometry::Space* clipSpace = nullptr) {
    if (spec.count > kMaxGeneratedAtoms)
        throw Lattice::Exception<RandomSpec>("requested {} atoms exceeds safety cap {}", spec.count,
                                             kMaxGeneratedAtoms);

    ParticleDynamics::ParticleBatch out;
    if (spec.count == 0) return out;

    const glm::vec3 origin = space.origin();
    const glm::vec3 size = space.size();
    const glm::bvec3 periodic = space.periodic();
    const Geometry::Space& imgSpace = clipSpace ? *clipSpace : space;

    const bool checkSpacing = spec.spacing > 0.0f;
    const float spacing2 = spec.spacing * spec.spacing;
    glm::vec3 cellSize{std::max(spec.spacing, 1e-3f)};
    glm::ivec3 cellCount{0};
    if (checkSpacing) {
        for (int a = 0; a < 3; ++a) {
            if (periodic[a] && size[a] > 0.0f) {
                cellCount[a] = std::max<int32_t>(1, static_cast<int32_t>(std::floor(size[a] / spec.spacing)));
                cellSize[a] = size[a] / static_cast<float>(cellCount[a]);
            }
        }
    }

    auto cellOf = [&](glm::vec3 p) -> detail::CellKey {
        const glm::vec3 rel = (p - origin) / cellSize;
        int32_t cx = static_cast<int32_t>(std::floor(rel.x));
        int32_t cy = static_cast<int32_t>(std::floor(rel.y));
        int32_t cz = static_cast<int32_t>(std::floor(rel.z));
        if (cellCount.x > 0) cx = detail::wrapCell(cx, cellCount.x);
        if (cellCount.y > 0) cy = detail::wrapCell(cy, cellCount.y);
        if (cellCount.z > 0) cz = detail::wrapCell(cz, cellCount.z);
        return {cx, cy, cz};
    };

    std::unordered_map<detail::CellKey, std::vector<size_t>, detail::CellKeyHash> grid;
    if (checkSpacing) grid.reserve(spec.count);

    auto crowded = [&](glm::vec3 p, detail::CellKey ck) {
        const int32_t rx = cellCount.x == 1 ? 0 : 1;
        const int32_t ry = cellCount.y == 1 ? 0 : 1;
        const int32_t rz = cellCount.z == 1 ? 0 : 1;
        for (int32_t dx = -rx; dx <= rx; ++dx) {
            const int32_t nx = cellCount.x > 0 ? detail::wrapCell(ck.x + dx, cellCount.x) : ck.x + dx;
            for (int32_t dy = -ry; dy <= ry; ++dy) {
                const int32_t ny = cellCount.y > 0 ? detail::wrapCell(ck.y + dy, cellCount.y) : ck.y + dy;
                for (int32_t dz = -rz; dz <= rz; ++dz) {
                    const int32_t nz = cellCount.z > 0 ? detail::wrapCell(ck.z + dz, cellCount.z) : ck.z + dz;
                    const auto it = grid.find({nx, ny, nz});
                    if (it == grid.end()) continue;
                    for (const size_t idx : it->second) {
                        const glm::vec3 d = imgSpace.minimumImage(p - out.positions[idx]);
                        if (glm::dot(d, d) < spacing2) return true;
                    }
                }
            }
        }
        return false;
    };

    out.positions.reserve(spec.count);
    std::mt19937 rng(spec.seed);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    const size_t maxTries = std::max<size_t>(spec.count * 64, 1024);
    for (size_t tries = 0; out.positions.size() < spec.count && tries < maxTries; ++tries) {
        const glm::vec3 p = origin + glm::vec3(unit(rng), unit(rng), unit(rng)) * size;
        if (field.distance(p) < spec.margin) continue;
        if (vesselClip && vesselClip->distance(p) < spec.margin) continue;
        if (checkSpacing) {
            const auto ck = cellOf(p);
            if (crowded(p, ck)) continue;
            grid[ck].push_back(out.positions.size());
        }
        out.positions.push_back(p);
    }

    out.dataIds.assign(out.positions.size(), spec.dataId);
    detail::assignVelocities(out, spec.speed, spec.drift, spec.seed);
    return out;
}

/// Заполнение области `field` кристаллической решёткой (`sc` / `bcc` / `fcc`) за `O(N)`.
inline ParticleDynamics::ParticleBatch generateLattice(const Geometry::Space& space, const Geometry::Field& field,
                                                       const LatticeSpec& spec,
                                                       const Geometry::Field* vesselClip = nullptr) {
    if (!std::isfinite(spec.spacing) || spec.spacing <= 0.0f)
        throw Lattice::Exception<LatticeSpec>("lattice spacing must be positive and finite");

    constexpr std::array<glm::vec3, 1> kSc{{{0.0f, 0.0f, 0.0f}}};
    constexpr std::array<glm::vec3, 2> kBcc{{{0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}}};
    constexpr std::array<glm::vec3, 4> kFcc{
        {{0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.0f}, {0.5f, 0.0f, 0.5f}, {0.0f, 0.5f, 0.5f}}};
    std::span<const glm::vec3> basis = kFcc;
    if (spec.kind == LatticeKind::Sc) basis = kSc;
    if (spec.kind == LatticeKind::Bcc) basis = kBcc;

    const glm::vec3 origin = space.origin();
    const glm::vec3 size = space.size();
    const glm::bvec3 periodic = space.periodic();
    const glm::vec3 hi = origin + size;
    const int64_t nx = std::max<int64_t>(1, static_cast<int64_t>(std::ceil(size.x / spec.spacing)));
    const int64_t ny = std::max<int64_t>(1, static_cast<int64_t>(std::ceil(size.y / spec.spacing)));
    const int64_t nz = std::max<int64_t>(1, static_cast<int64_t>(std::ceil(size.z / spec.spacing)));

    const double estCells = double(nx) * double(ny) * double(nz) * double(basis.size());
    if (estCells > double(kMaxGeneratedAtoms) * 8.0)
        throw Lattice::Exception<LatticeSpec>("lattice grid ({}x{}x{}) exceeds safety limit", nx, ny, nz);

    ParticleDynamics::ParticleBatch out;
    out.positions.reserve(static_cast<size_t>(std::min<double>(estCells, double(kMaxGeneratedAtoms))));

    const float seamEps = std::min(1e-4f, spec.spacing * 1e-3f);
    for (int64_t iz = 0; iz < nz; ++iz) {
        for (int64_t iy = 0; iy < ny; ++iy) {
            for (int64_t ix = 0; ix < nx; ++ix) {
                const glm::vec3 cellOrigin = origin + glm::vec3(float(ix), float(iy), float(iz)) * spec.spacing;
                for (const glm::vec3 b : basis) {
                    const glm::vec3 p = cellOrigin + b * spec.spacing;
                    if ((periodic.x && p.x >= hi.x - seamEps) || (!periodic.x && p.x > hi.x)) continue;
                    if ((periodic.y && p.y >= hi.y - seamEps) || (!periodic.y && p.y > hi.y)) continue;
                    if ((periodic.z && p.z >= hi.z - seamEps) || (!periodic.z && p.z > hi.z)) continue;
                    if (field.distance(p) < spec.margin) continue;
                    if (vesselClip && vesselClip->distance(p) < spec.margin) continue;
                    if (out.positions.size() >= kMaxGeneratedAtoms)
                        throw Lattice::Exception<LatticeSpec>("generated atoms exceed safety cap {}",
                                                              kMaxGeneratedAtoms);
                    out.positions.push_back(p);
                }
            }
        }
    }

    out.dataIds.assign(out.positions.size(), spec.dataId);
    detail::assignVelocities(out, spec.speed, spec.drift, spec.seed);
    return out;
}

} // namespace Generators
