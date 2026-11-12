#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Shape.hpp"

namespace Boundaries {

/// Why a shape text does not parse: the part at fault, [begin, end), and what would fit there.
struct ShapeError {
    std::string message;
    size_t begin = 0;
    size_t end = 0;
    std::vector<std::string> expected;
};

/**
 * A shape from text: `rounded(cylinder(1.4, 2.8), 0.3) - sphere(0.5)`.
 *
 *     shape := term (('+' | '-') term)*      union, difference; left to right
 *     term  := atom ('&' atom)*              intersection binds tighter
 *     atom  := name '(' arguments ')' | '(' shape ')'
 *
 * Primitives are centred at the origin; sizes are full sizes, angles are in degrees:
 * sphere(r), cube(a), box(x, y, z) (rectangle — the same), cylinder(r, h) and
 * capsule(r, l) along y, halfspace(nx, ny, nz, d); smooth(a, b, k), rounded(a, r) — in its size,
 * inflated(a, r) — grown by r, shell(a, t), move(a, x, y, z), rotate(a, x, y, z), scale(a, k);
 * tube(r) — unbounded along y;
 * periodic(a, x, y, z) — repeating with these periods (0 — not along that axis), outermost only.
 */
std::expected<Shape, ShapeError> parseShape(std::string_view text);

/// The functions of the language as `name(arguments)`.
std::span<const std::string_view> shapeSignatures();

}
