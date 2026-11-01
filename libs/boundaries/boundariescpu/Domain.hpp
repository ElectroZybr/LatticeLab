#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <boundaries/Shape.hpp>
#include <boundaries/ShapeText.hpp>
#include <boundaries/Space.hpp>

#include "Geometry.hpp"

namespace Boundaries::Cpu {

/// The region of a simulation: the box it lives in (origin, size, periodic axes) and the
/// SDF shape of its vessel, with the text it was written as (Boundaries::parseShape).
/// `version` grows with every change, so readers (the walls, the rendering) rebuild what
/// they made from it.
class Domain final {
public:
    static constexpr std::string_view DefaultShape = "cube(10)";

    /// Сосуд по умолчанию: DefaultShape в коробке [-2, 2) по каждой оси.
    Domain() : Domain(Space(glm::vec3(-2.0f), glm::vec3(4.0f)), *parseShape(DefaultShape), std::string(DefaultShape)) {}

    Domain(Space box, const Shape& shape, std::string text = {})
        : origin(box.origin()), size(box.size()), shape(std::move(text)), space_(box), geometry_(shape) {}

    /// The box and the shape as params show them; change them with the setters.
    glm::vec3 origin;
    glm::vec3 size;
    std::string shape;

    void setOrigin(glm::vec3 value) {
        origin = value;
        rebuildSpace();
    }

    std::expected<void, std::string> setSize(glm::vec3 value) {
        if (!(value.x > 0.0f && value.y > 0.0f && value.z > 0.0f))
            return std::unexpected("every side of the box must be positive");
        size = value;
        rebuildSpace();
        return {};
    }

    /// Форма текстом (parseShape); ошибка разбора — с местом и тем, что подошло бы.
    std::expected<void, ShapeError> setShapeText(std::string_view text) {
        auto parsed = parseShape(text);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        setShape(*parsed, std::string(text));
        return {};
    }

    void setShape(const Shape& value, std::string text = {}) {
        geometry_ = Geometry(value);
        shape = std::move(text);
        ++version_;
    }

    const Space& space() const noexcept { return space_; }
    const Geometry& geometry() const noexcept { return geometry_; }
    uint64_t version() const noexcept { return version_; }

private:
    void rebuildSpace() {
        space_ = Space(origin, size, space_.periodic());
        ++version_;
    }

    Space space_;
    Geometry geometry_;
    uint64_t version_ = 1;
};

}
