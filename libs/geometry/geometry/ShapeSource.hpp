#pragma once

#include <cstdint>
#include <memory>

#include "Program.hpp"
#include "Space.hpp"

namespace Geometry {

/// Неизменяемый снимок CSG/SDF-формы и ограничивающего пространства для читателей (рендера).
struct ShapeSnapshot {
    Space space;
    Program program;
    uint64_t version = 0;
};

/// Контракт источника CSG/SDF-формы: читатели получают актуальный lock-free снимок без сериализации.
struct ShapeSourceAPI {
    virtual ~ShapeSourceAPI() = default;
    virtual std::shared_ptr<const ShapeSnapshot> shapeSnapshot() const noexcept = 0;
};

} // namespace Geometry
