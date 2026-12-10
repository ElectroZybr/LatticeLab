#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Program.hpp"
#include "Space.hpp"

namespace Geometry {

/// An axis-aligned box holding a shape: along an axis the shape does not bound, the side is infinite; an empty one
/// (min > max) holds nothing.
struct Bounds {
    glm::vec3 min{-std::numeric_limits<float>::infinity()};
    glm::vec3 max{std::numeric_limits<float>::infinity()};

    bool empty() const noexcept { return glm::any(glm::greaterThan(min, max)); }
    /// Finite on every side.
    bool bounded() const noexcept {
        return glm::all(glm::lessThan(glm::abs(min), glm::vec3(std::numeric_limits<float>::infinity()))) &&
               glm::all(glm::lessThan(glm::abs(max), glm::vec3(std::numeric_limits<float>::infinity())));
    }
};

/**
 * A region of space built from primitives, booleans, blends and transforms.
 *
 * A shape describes where points may be inside; its surface is the boundary. It is a value:
 * combining shapes concatenates their postfix code, transforms fold into each primitive's
 * world -> local map, so the compiled program has no transform instructions.
 *
 * Transforms are rigid plus uniform scale: distances stay exact distances (smooth
 * blends give a bound, still fine for normals and soft forces).
 */
class Shape final {
public:
    static Shape sphere(float radius);
    static Shape box(glm::vec3 halfExtents);
    static Shape capsule(glm::vec3 a, glm::vec3 b, float radius);
    /// Capped cylinder along local y, centered at the origin.
    static Shape cylinder(float radius, float halfHeight);
    /// Region dot(normal, p) <= offset.
    static Shape halfSpace(glm::vec3 normal, float offset);
    /// Unbounded cylinder along local y (for periodic channels).
    static Shape infiniteCylinder(float radius);

    friend Shape operator|(Shape a, Shape b); // union
    friend Shape operator&(Shape a, Shape b); // intersection
    friend Shape operator-(Shape a, Shape b); // a minus b
    static Shape smoothUnion(Shape a, Shape b, float k);

    /// Convex edges and corners rounded with `radius`, the size kept: the shape shrinks by the radius down to its
    /// primitives and grows back. Exact for primitives, their intersections and differences; a union rounds each part
    /// on its own. A radius larger than a primitive is refused.
    Shape rounded(float radius) &&;
    /// The shape grown by `radius` (d - r): its convex edges and corners round with it.
    Shape inflated(float radius) &&;
    /// Thin layer around the surface, `halfThickness` to each side.
    Shape shell(float halfThickness) &&;

    Shape translated(glm::vec3 offset) &&;
    Shape rotated(glm::quat rotation) &&;
    Shape scaled(float factor) &&;

    /// The shape repeating along axes, `period` per axis (0 - not repeating); along a repeating axis it is the same
    /// at x and x + period, and its box is one period centred at the origin. Goes outermost: a periodic shape takes no
    /// further operation.
    Shape periodic(glm::vec3 period) &&;
    glm::vec3 period() const noexcept { return period_; }
    bool repeats() const noexcept { return glm::any(glm::greaterThan(period_, glm::vec3(0.0f))); }

    /// Surface property / rigid motion of every primitive of this shape.
    Shape material(uint32_t index) &&;
    Shape motion(uint32_t index) &&;

    /// A box holding the shape: exact for primitives and their unions and intersections; a difference keeps the box
    /// of what is cut from, blends and inflation grow by how far they can reach. A tube and a half-space leave their
    /// open sides infinite.
    Bounds bounds() const;

    Program compile() const;
    const std::vector<Instruction>& code() const noexcept { return code_; }

private:
    explicit Shape(Instruction primitive);
    static Shape binary(Op op, Shape a, Shape b, float parameter = 0.0f);
    Shape unary(Op op, float parameter) &&;
    /// Apply world map `inverse` (new world -> old world) to every primitive.
    Shape transformed(const glm::mat4& inverse, float scale) &&;

    /// Refuses an operation on a periodic shape.
    void requireOutermost() const;

    std::vector<Instruction> code_;
    glm::vec3 period_{0.0f};
};

/// The enclosing space for `shape`, padded by `marginFraction` of the largest finite extent
/// and one period centered at the origin along each repeating axis.
Space spaceOf(const Shape& shape, float marginFraction = 0.05f);

}
