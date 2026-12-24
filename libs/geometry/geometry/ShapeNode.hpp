#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "Shape.hpp"

namespace Geometry {

/// Бинарная CSG-операция узла дерева геометрии относительно накопленной формы предыдущих соседей.
enum class CsgOp : uint8_t { Add, Subtract, Intersect, SmoothAdd };

inline constexpr const char* CsgOpNames[] = {"add", "subtract", "intersect", "smooth_add"};

inline std::optional<CsgOp> parseCsgOp(std::string_view name) noexcept {
    if (name == "add") return CsgOp::Add;
    if (name == "subtract") return CsgOp::Subtract;
    if (name == "intersect") return CsgOp::Intersect;
    if (name == "smooth_add") return CsgOp::SmoothAdd;
    return std::nullopt;
}

inline constexpr std::string_view csgOpName(CsgOp op) noexcept {
    switch (op) {
    case CsgOp::Add: return "add";
    case CsgOp::Subtract: return "subtract";
    case CsgOp::Intersect: return "intersect";
    case CsgOp::SmoothAdd: return "smooth_add";
    }
    return "add";
}

/// Контракт параметризуемого узла CSG/SDF-дерева (примитив, формула или группа).
struct ShapeNodeAPI {
    virtual ~ShapeNodeAPI() = default;
    /// Текущая форма узла (или `std::nullopt` для пустой группы).
    virtual std::optional<Shape> buildShape() const = 0;
    virtual CsgOp csgOp() const noexcept { return CsgOp::Add; }
    virtual float smooth() const noexcept { return 0.0f; }
    /// Монотонная ревизия: меняется при любом изменении параметров узла или его поддерева.
    virtual uint64_t shapeRevision() const noexcept { return 0; }
};

/// Сворачивает упорядоченный список узлов `ShapeNodeAPI` в единую `Shape` слева направо.
inline std::optional<Shape> combineShapes(std::span<ShapeNodeAPI* const> nodes) {
    std::optional<Shape> acc;
    for (const ShapeNodeAPI* node : nodes) {
        if (!node) continue;
        auto piece = node->buildShape();
        if (!piece) continue;
        if (!acc) {
            acc = std::move(*piece);
            continue;
        }
        switch (node->csgOp()) {
        case CsgOp::Add: acc = std::move(*acc) | std::move(*piece); break;
        case CsgOp::Subtract: acc = std::move(*acc) - std::move(*piece); break;
        case CsgOp::Intersect: acc = std::move(*acc) & std::move(*piece); break;
        case CsgOp::SmoothAdd: {
            const float k = node->smooth();
            acc = k > 0.0f ? Shape::smoothUnion(std::move(*acc), std::move(*piece), k)
                           : (std::move(*acc) | std::move(*piece));
            break;
        }
        }
    }
    return acc;
}

/// Компактный отпечаток состава, порядка и ревизий списка узлов `ShapeNodeAPI` (для отслеживания правок).
inline uint64_t combineShapeRevisions(std::span<ShapeNodeAPI* const> nodes) noexcept {
    uint64_t h = 14695981039346656037ull ^ static_cast<uint64_t>(nodes.size());
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    for (const ShapeNodeAPI* node : nodes) {
        mix(reinterpret_cast<std::uintptr_t>(node));
        if (node) mix(node->shapeRevision());
    }
    return h;
}

} // namespace Geometry
