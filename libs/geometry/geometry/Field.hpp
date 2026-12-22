#pragma once

#include <cstdint>
#include <span>

#include <glm/glm.hpp>

#include <geometry/Program.hpp>
#include <geometry/Shape.hpp>

namespace Geometry {

/// Distance from a point to the nearest surface and what that surface is.
struct Sample {
    float distance;    // > 0 inside the region, < 0 outside, |distance| to the surface
    uint32_t material; // property index of the nearest surface
    uint32_t motion;   // rigid motion index of the nearest surface
};

/**
 * Evaluates a geometry program on the CPU (the same program runs on the GPU).
 *
 * Points are evaluated in blocks: one instruction at a time over a whole block, so
 * the dispatch is per block, not per point, and the inner loops are uniform.
 */
class Field final {
public:
    explicit Field(Program program);
    explicit Field(const Shape& shape) : Field(shape.compile()) {}

    Sample sample(glm::vec3 point) const;
    float distance(glm::vec3 point) const { return sample(point).distance; }

    /// Unit gradient of the distance: away from the boundary, into the region. Analytic —
    /// carried through the program with the distance (one evaluation).
    glm::vec3 normal(glm::vec3 point) const;

    /// Normals of SoA points (analytic, one pass).
    void normals(std::span<const float> x, std::span<const float> y, std::span<const float> z, std::span<float> nx,
                 std::span<float> ny, std::span<float> nz) const;

    /// Distances (and optionally materials) of SoA points.
    void evaluate(std::span<const float> x, std::span<const float> y, std::span<const float> z,
                  std::span<float> distance, std::span<uint32_t> material = {}) const;

    /// Stateless evaluation directly over a program instruction span.
    static void evaluate(std::span<const Instruction> code, std::span<const float> x, std::span<const float> y,
                         std::span<const float> z, std::span<float> distance, std::span<uint32_t> material = {});
    static void normals(std::span<const Instruction> code, std::span<const float> x, std::span<const float> y,
                        std::span<const float> z, std::span<float> nx, std::span<float> ny, std::span<float> nz);

    const Program& program() const noexcept { return program_; }

private:
    Program program_;
};

}
