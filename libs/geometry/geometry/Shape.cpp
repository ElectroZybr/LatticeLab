#include "Shape.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/gtc/matrix_transform.hpp>
#include <lattice-tools/Exception.hpp>

namespace Geometry {

using Error = Lattice::Exception<Shape>;

namespace {

Instruction primitive(Op op, glm::vec4 first, glm::vec4 second = {}) {
    Instruction instruction{.op = op};
    instruction.params[0] = first;
    instruction.params[1] = second;
    return instruction;
}

void requirePositive(float value, const char* what) {
    if (!std::isfinite(value) || value <= 0.0f) throw Error("{} must be positive and finite, got {}", what, value);
}

glm::mat4 rows(const Instruction& instruction) {
    glm::mat4 map(1.0f);
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 4; ++column) map[column][row] = instruction.local[row][column];
    return map;
}

void setRows(Instruction& instruction, const glm::mat4& map) {
    for (int row = 0; row < 3; ++row) instruction.local[row] = {map[0][row], map[1][row], map[2][row], map[3][row]};
}

}

Shape::Shape(Instruction instruction) : code_{instruction} {}

Shape Shape::sphere(float radius) {
    requirePositive(radius, "sphere radius");
    return Shape{primitive(Op::Sphere, {radius, 0, 0, 0})};
}

Shape Shape::box(glm::vec3 halfExtents) {
    for (int axis = 0; axis < 3; ++axis) requirePositive(halfExtents[axis], "box half extent");
    return Shape{primitive(Op::Box, glm::vec4(halfExtents, 0))};
}

Shape Shape::capsule(glm::vec3 a, glm::vec3 b, float radius) {
    requirePositive(radius, "capsule radius");
    return Shape{primitive(Op::Capsule, glm::vec4(a, 0), glm::vec4(b, radius))};
}

Shape Shape::cylinder(float radius, float halfHeight) {
    requirePositive(radius, "cylinder radius");
    requirePositive(halfHeight, "cylinder half height");
    return Shape{primitive(Op::Cylinder, {radius, halfHeight, 0, 0})};
}

Shape Shape::halfSpace(glm::vec3 normal, float offset) {
    const float length = glm::length(normal);
    requirePositive(length, "half-space normal length");
    return Shape{primitive(Op::HalfSpace, glm::vec4(normal / length, offset / length))};
}

Shape Shape::infiniteCylinder(float radius) {
    requirePositive(radius, "cylinder radius");
    return Shape{primitive(Op::InfiniteCylinder, {radius, 0, 0, 0})};
}

void Shape::requireOutermost() const {
    if (repeats()) throw Error("periodic() goes outermost: put the whole shape inside it");
}

Shape Shape::periodic(glm::vec3 period) && {
    requireOutermost();
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(period[axis]) || period[axis] < 0.0f)
            throw Error("a period must be zero or positive and finite, got {}", period[axis]);
    if (!glm::any(glm::greaterThan(period, glm::vec3(0.0f)))) throw Error("periodic() needs a period along an axis");
    period_ = period;
    return std::move(*this);
}

Shape Shape::binary(Op op, Shape a, Shape b, float parameter) {
    a.requireOutermost();
    b.requireOutermost();
    a.code_.insert(a.code_.end(), b.code_.begin(), b.code_.end());
    a.code_.push_back(primitive(op, {parameter, 0, 0, 0}));
    return a;
}

Shape operator|(Shape a, Shape b) { return Shape::binary(Op::Union, std::move(a), std::move(b)); }
Shape operator&(Shape a, Shape b) { return Shape::binary(Op::Intersect, std::move(a), std::move(b)); }
Shape operator-(Shape a, Shape b) { return Shape::binary(Op::Subtract, std::move(a), std::move(b)); }

Shape Shape::smoothUnion(Shape a, Shape b, float k) {
    requirePositive(k, "smooth union radius");
    return binary(Op::SmoothUnion, std::move(a), std::move(b), k);
}

Shape Shape::unary(Op op, float parameter) && {
    requireOutermost();
    code_.push_back(primitive(op, {parameter, 0, 0, 0}));
    return std::move(*this);
}

namespace {

// The start of the subtree of postfix `code` that ends just before `end`.
size_t subtreeStart(const std::vector<Instruction>& code, size_t end) {
    for (int needed = 1; needed > 0;) {
        const Op op = code[--end].op;
        needed += isPrimitive(op) ? -1 : isBinary(op) ? 1 : 0;
    }
    return end;
}

// A primitive's size grown by `by` (world units); a size below zero is refused.
void grow(Instruction& primitive, float by) {
    const float local = by / primitive.scale;
    glm::vec4* p = primitive.params;
    float smallest = 0.0f;
    switch (primitive.op) {
    case Op::Sphere:
    case Op::InfiniteCylinder: smallest = p[0].x += local; break;
    case Op::Box:
        p[0] += glm::vec4(glm::vec3(local), 0.0f);
        smallest = std::min({p[0].x, p[0].y, p[0].z});
        break;
    case Op::Capsule: smallest = p[1].w += local; break;
    case Op::Cylinder:
        p[0].x += local;
        p[0].y += local;
        smallest = std::min(p[0].x, p[0].y);
        break;
    case Op::HalfSpace: p[0].w += local; break;
    default: break;
    }
    if (smallest < 0.0f) throw Error("the rounding radius is larger than a primitive of the shape");
}

// The shape of the subtree ending before `end` moved out by `by` (in by -by): exact for primitives, intersections
// and differences (a difference moves what it cuts the other way); a union moves each part on its own.
void offset(std::vector<Instruction>& code, size_t end, float by) {
    Instruction& root = code[end - 1];
    if (isPrimitive(root.op)) return grow(root, by);
    float& parameter = root.params[0].x;
    if (isBinary(root.op)) {
        const size_t second = subtreeStart(code, end - 1);
        offset(code, end - 1, root.op == Op::Subtract ? -by : by);
        offset(code, second, by);
        return;
    }
    if (root.op == Op::Shell) {
        parameter += by;
        if (parameter <= 0.0f) throw Error("the rounding radius is larger than a shell's half thickness");
        return;
    }
    // Round: its own radius takes the offset first, the rest goes inside.
    if (parameter + by >= 0.0f) {
        parameter += by;
        return;
    }
    const float rest = parameter + by;
    parameter = 0.0f;
    offset(code, end - 1, rest);
}

}

Shape Shape::rounded(float radius) && {
    requirePositive(radius, "rounding radius");
    requireOutermost();
    offset(code_, code_.size(), -radius);
    return std::move(*this).unary(Op::Round, radius);
}

Shape Shape::inflated(float radius) && {
    requirePositive(radius, "inflation radius");
    return std::move(*this).unary(Op::Round, radius);
}

Shape Shape::shell(float halfThickness) && {
    requirePositive(halfThickness, "shell half thickness");
    return std::move(*this).unary(Op::Shell, halfThickness);
}

Shape Shape::transformed(const glm::mat4& inverse, float scale) && {
    requireOutermost();
    for (auto& instruction : code_) {
        if (isPrimitive(instruction.op)) {
            setRows(instruction, rows(instruction) * inverse);
            instruction.scale *= scale;
        } else if (instruction.op != Op::Union && instruction.op != Op::Intersect && instruction.op != Op::Subtract) {
            // Blend radius, rounding and thickness are distances: they scale with the shape.
            instruction.params[0].x *= scale;
        }
    }
    return std::move(*this);
}

Shape Shape::translated(glm::vec3 offset) && {
    return std::move(*this).transformed(glm::translate(glm::mat4(1.0f), -offset), 1.0f);
}

Shape Shape::rotated(glm::quat rotation) && {
    return std::move(*this).transformed(glm::mat4_cast(glm::inverse(glm::normalize(rotation))), 1.0f);
}

Shape Shape::scaled(float factor) && {
    requirePositive(factor, "scale factor");
    return std::move(*this).transformed(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f / factor)), factor);
}

Shape Shape::material(uint32_t index) && {
    for (auto& instruction : code_)
        if (isPrimitive(instruction.op)) instruction.material = index;
    return std::move(*this);
}

Shape Shape::motion(uint32_t index) && {
    for (auto& instruction : code_)
        if (isPrimitive(instruction.op)) instruction.motion = index;
    return std::move(*this);
}

namespace {

constexpr float Infinity = std::numeric_limits<float>::infinity();

Bounds grown(Bounds bounds, float by) {
    if (bounds.empty()) return bounds;
    bounds.min -= by;
    bounds.max += by;
    return bounds;
}

Bounds joined(const Bounds& a, const Bounds& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return {glm::min(a.min, b.min), glm::max(a.max, b.max)};
}

// A box in local coordinates of a primitive, centered `center` with half sizes `half` (infinite: unbounded), in the
// world: the world → local map is affine, so its inverse sends the box to one whose half size along a world axis is
// the sum of |coefficient| × local half size. An infinite local side reaches every world axis it maps onto.
Bounds toWorld(const glm::mat4& toLocal, glm::vec3 center, glm::vec3 half) {
    const glm::mat4 toWorld = glm::inverse(toLocal);
    Bounds result;
    for (int axis = 0; axis < 3; ++axis) {
        float reach = 0.0f, middle = toWorld[3][axis];
        bool open = false;
        for (int local = 0; local < 3; ++local) {
            const float weight = toWorld[local][axis];
            if (std::abs(weight) < 1e-6f) continue;
            if (std::isinf(half[local]))
                open = true;
            else {
                reach += std::abs(weight) * half[local];
                middle += weight * center[local];
            }
        }
        result.min[axis] = open ? -Infinity : middle - reach;
        result.max[axis] = open ? Infinity : middle + reach;
    }
    return result;
}

// dot(n, local) <= d in the world: one side bounded only when its normal lies along an axis.
Bounds halfSpaceBounds(const Instruction& instruction, const glm::mat4& toLocal) {
    const glm::vec3 n = instruction.params[0];
    glm::vec3 normal = glm::transpose(glm::mat3(toLocal)) * n;
    float offset = instruction.params[0].w - glm::dot(n, glm::vec3(toLocal[3]));
    const float length = glm::length(normal);
    normal /= length;
    offset /= length;
    Bounds result;
    for (int axis = 0; axis < 3; ++axis)
        if (std::abs(std::abs(normal[axis]) - 1.0f) < 1e-5f) {
            if (normal[axis] > 0)
                result.max[axis] = offset;
            else
                result.min[axis] = -offset;
        }
    return result;
}

Bounds primitiveBounds(const Instruction& instruction) {
    const glm::mat4 toLocal = rows(instruction);
    const glm::vec4* p = instruction.params;
    switch (instruction.op) {
    case Op::Sphere: return toWorld(toLocal, {}, glm::vec3(p[0].x));
    case Op::Box: return toWorld(toLocal, {}, glm::vec3(p[0]));
    case Op::Capsule: {
        const glm::vec3 a = p[0], b = p[1];
        return toWorld(toLocal, (a + b) * 0.5f, glm::abs(b - a) * 0.5f + p[1].w);
    }
    case Op::Cylinder: return toWorld(toLocal, {}, {p[0].x, p[0].y, p[0].x});
    case Op::InfiniteCylinder: return toWorld(toLocal, {}, {p[0].x, Infinity, p[0].x});
    case Op::HalfSpace: return halfSpaceBounds(instruction, toLocal);
    default: return {};
    }
}

}

Bounds Shape::bounds() const {
    std::vector<Bounds> stack;
    for (const auto& instruction : code_) {
        if (isPrimitive(instruction.op)) {
            stack.push_back(primitiveBounds(instruction));
            continue;
        }
        const float parameter = instruction.params[0].x;
        if (!isBinary(instruction.op)) {
            // Inflation moves the surface out by its radius, a shell by its half thickness.
            stack.back() = grown(stack.back(), parameter);
            continue;
        }
        const Bounds b = stack.back();
        stack.pop_back();
        Bounds& a = stack.back();
        switch (instruction.op) {
        case Op::Union: a = joined(a, b); break;
        case Op::Intersect: a = {glm::max(a.min, b.min), glm::min(a.max, b.max)}; break;
        case Op::Subtract: break;
        // The blend lowers the distance by at most k / 4 (Geometry): the surface moves out no further.
        case Op::SmoothUnion: a = grown(joined(a, b), parameter * 0.25f); break;
        default: break;
        }
    }
    Bounds result = stack.size() == 1 ? stack.back() : Bounds{};
    // Along a repeating axis the box is one period, wherever the shape reaches.
    for (int axis = 0; axis < 3; ++axis)
        if (period_[axis] > 0.0f) {
            result.min[axis] = -period_[axis] * 0.5f;
            result.max[axis] = period_[axis] * 0.5f;
        }
    return result;
}

Program Shape::compile() const {
    Program program{.code = code_};
    uint32_t depth = 0;
    for (const auto& instruction : code_) {
        if (isPrimitive(instruction.op)) {
            program.depth = std::max(program.depth, ++depth);
        } else if (isBinary(instruction.op)) {
            if (depth < 2) throw Error("operation needs two shapes on the stack");
            --depth;
        } else if (depth < 1) {
            throw Error("operation needs a shape on the stack");
        }
    }
    if (depth != 1) throw Error("program leaves {} shapes on the stack, expected one", depth);
    return program;
}

Space spaceOf(const Shape& shape, float marginFraction) {
    const Bounds bounds = shape.bounds();
    if (bounds.empty()) throw Error("the shape holds nothing");
    const glm::vec3 period = shape.period();
    constexpr std::string_view Axes = "xyz";
    float largest = 0.0f;
    for (int axis = 0; axis < 3; ++axis) {
        if (period[axis] > 0.0f) continue;
        if (!std::isfinite(bounds.min[axis]) || !std::isfinite(bounds.max[axis]))
            throw Error("the shape is open along {}: close it, or repeat it along {} with periodic(...)", Axes[axis],
                        Axes[axis]);
        largest = std::max(largest, bounds.max[axis] - bounds.min[axis]);
    }
    const float margin = marginFraction * largest;
    glm::vec3 origin, size;
    for (int axis = 0; axis < 3; ++axis) {
        origin[axis] = period[axis] > 0.0f ? -period[axis] * 0.5f : bounds.min[axis] - margin;
        size[axis] = period[axis] > 0.0f ? period[axis] : bounds.max[axis] - bounds.min[axis] + 2.0f * margin;
    }
    return Space(origin, size, glm::greaterThan(period, glm::vec3(0.0f)));
}

}