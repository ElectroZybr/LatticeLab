#include "Walls.hpp"

#include <algorithm>
#include <array>

#include <boundaries/Materials.hpp>

namespace Boundaries::Cpu {
namespace {

constexpr size_t Chunk = 256;

float maxSoftRange(std::span<const Material> materials) noexcept {
    float range = 0.0f;
    for (const auto& m : materials)
        if (m.law == Laws::Soft::id) range = std::max(range, Laws::Soft::range(m));
    return range;
}

void addWallForces(std::span<const Geometry::Instruction> code, std::span<const Material> materials, float forceRange,
                   std::span<const float> x, std::span<const float> y, std::span<const float> z, std::span<float> fx,
                   std::span<float> fy, std::span<float> fz) {
    if (forceRange <= 0.0f) return;
    std::array<float, Chunk> distance;
    std::array<uint32_t, Chunk> material;
    std::array<uint32_t, Chunk> selected;
    std::array<float, Chunk> sx, sy, sz, nx, ny, nz;

    for (size_t begin = 0; begin < x.size(); begin += Chunk) {
        const size_t n = std::min(Chunk, x.size() - begin);
        Geometry::Field::evaluate(code, x.subspan(begin, n), y.subspan(begin, n), z.subspan(begin, n),
                                  std::span(distance).first(n), std::span(material).first(n));

        size_t count = 0;
        for (size_t i = 0; i < n; ++i)
            if (distance[i] < forceRange && materials[material[i]].law == Laws::Soft::id)
                selected[count++] = uint32_t(i);
        if (!count) continue;

        for (size_t j = 0; j < count; ++j) {
            const size_t i = begin + selected[j];
            sx[j] = x[i], sy[j] = y[i], sz[j] = z[i];
        }
        Geometry::Field::normals(code, std::span(sx).first(count), std::span(sy).first(count),
                                 std::span(sz).first(count), std::span(nx).first(count), std::span(ny).first(count),
                                 std::span(nz).first(count));

        for (size_t j = 0; j < count; ++j) {
            const size_t local = selected[j];
            const size_t i = begin + local;
            const Contact contact{.distance = distance[local], .normal = {nx[j], ny[j], nz[j]}};
            const glm::vec3 force = Laws::Soft::force(contact, materials[material[local]]);
            fx[i] += force.x, fy[i] += force.y, fz[i] += force.z;
        }
    }
}

void constrainGeometry(std::span<const Geometry::Instruction> code, std::span<const Material> materials,
                       const Walls::Columns& p) {
    std::array<float, Chunk> distance;
    std::array<uint32_t, Chunk> material;
    std::array<uint32_t, Chunk> index;
    std::array<float, Chunk> sx, sy, sz, sd, nx, ny, nz;

    for (size_t begin = 0; begin < p.x.size(); begin += Chunk) {
        const size_t n = std::min(Chunk, p.x.size() - begin);
        Geometry::Field::evaluate(code, p.x.subspan(begin, n), p.y.subspan(begin, n), p.z.subspan(begin, n),
                                  std::span(distance).first(n), std::span(material).first(n));

        size_t count = 0;
        for (size_t i = 0; i < n; ++i)
            if (distance[i] < 0.0f && materials[material[i]].law == Laws::Hard::id) {
                const size_t k = begin + i;
                index[count] = uint32_t(i);
                sx[count] = p.x[k], sy[count] = p.y[k], sz[count] = p.z[k], sd[count] = distance[i];
                ++count;
            }
        if (!count) continue;

        const auto sxSpan = std::span(sx).first(count);
        const auto sySpan = std::span(sy).first(count);
        const auto szSpan = std::span(sz).first(count);
        const auto sdSpan = std::span(sd).first(count);
        const auto nxSpan = std::span(nx).first(count);
        const auto nySpan = std::span(ny).first(count);
        const auto nzSpan = std::span(nz).first(count);

        for (int pass = 0; pass < Laws::Hard::ProjectionPasses; ++pass) {
            Geometry::Field::normals(code, sxSpan, sySpan, szSpan, nxSpan, nySpan, nzSpan);
            bool inside = false;
            for (size_t j = 0; j < count; ++j)
                if (sd[j] < 0.0f) {
                    sx[j] -= nx[j] * sd[j], sy[j] -= ny[j] * sd[j], sz[j] -= nz[j] * sd[j];
                    inside = true;
                }
            if (!inside) break;
            Geometry::Field::evaluate(code, sxSpan, sySpan, szSpan, sdSpan);
        }
        Geometry::Field::normals(code, sxSpan, sySpan, szSpan, nxSpan, nySpan, nzSpan);

        for (size_t j = 0; j < count; ++j) {
            const size_t k = begin + index[j];
            const glm::vec3 velocity =
                Laws::Hard::reflect({p.vx[k], p.vy[k], p.vz[k]}, {nx[j], ny[j], nz[j]}, materials[material[index[j]]]);
            p.x[k] = sx[j], p.y[k] = sy[j], p.z[k] = sz[j];
            p.vx[k] = velocity.x, p.vy[k] = velocity.y, p.vz[k] = velocity.z;
        }
    }
}

} // namespace

Walls::Walls(const Geometry::Field& geometry, std::vector<Material> materials)
    : geometry_(geometry), materials_(std::move(materials)),
      forceRange_(checkMaterials(geometry_.program(), materials_)) {}

void Walls::addForces(std::span<const float> x, std::span<const float> y, std::span<const float> z, std::span<float> fx,
                      std::span<float> fy, std::span<float> fz) const {
    addWallForces(geometry_.program().code, materials_, forceRange_, x, y, z, fx, fy, fz);
}

void Walls::constrain(const Columns& p) const { constrainGeometry(geometry_.program().code, materials_, p); }

void wallConstraintScalar(Compute::CpuPass& pass, Data::Cpu::Field<Pos>& pos, Data::Cpu::Field<Vel>& vel,
                          const Data::Cpu::Array<Geometry::Instruction>& code,
                          const Data::Cpu::Array<Material>& materials) {
    const size_t begin = pass.begin(), count = pass.end() - begin;
    constrainGeometry(code.values(), materials.values(),
                      {.x = pos.column(0).subspan(begin, count),
                       .y = pos.column(1).subspan(begin, count),
                       .z = pos.column(2).subspan(begin, count),
                       .vx = vel.column(0).subspan(begin, count),
                       .vy = vel.column(1).subspan(begin, count),
                       .vz = vel.column(2).subspan(begin, count)});
}

void wallForceScalar(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& pos,
                     Compute::Sum<Data::Cpu::Field<Force>> force, const Data::Cpu::Array<Geometry::Instruction>& code,
                     const Data::Cpu::Array<Material>& materials) {
    const size_t begin = pass.begin(), count = pass.end() - begin;
    addWallForces(code.values(), materials.values(), maxSoftRange(materials.values()),
                  pos.column(0).subspan(begin, count), pos.column(1).subspan(begin, count),
                  pos.column(2).subspan(begin, count), force.column(0).subspan(begin, count),
                  force.column(1).subspan(begin, count), force.column(2).subspan(begin, count));
}

} // namespace Boundaries::Cpu
