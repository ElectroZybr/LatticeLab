#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <boundaries/Shape.hpp>
#include <boundaries/ShapeText.hpp>
#include <boundaries/Space.hpp>

#include <lattice-tools/Exception.hpp>

#include "Checks.hpp"
#include "Geometry.hpp"

namespace Boundaries::Cpu {

/// The region of a simulation: the SDF shape of its vessel, with the text it was written as (Boundaries::parseShape),
/// and the box it lives in — not set apart, but the bounds of the shape with a margin, one period along an axis it
/// repeats along. `version` grows with every change, so readers (the walls, the rendering) rebuild what they made from
/// it.
class Domain final {
public:
    static constexpr std::string_view DefaultShape = "cube(10)";
    /// Room the box leaves around a bounded shape, a share of its largest side: the walls are meshed with cells on
    /// both sides of them.
    static constexpr float Margin = 0.05f;

    Domain() : Domain(*parseShape(DefaultShape), std::string(DefaultShape)) {}

    /// Throws when the shape holds nothing, is open along an axis it does not repeat along, or tears at its seam.
    explicit Domain(const Shape& shape, std::string text = {})
        : shape(std::move(text)), space_(spaceOf(shape)), geometry_(shape) {
        checkPeriodicSeams(space_, geometry_);
    }

    /// The shape as the param shows it; change it with the setters.
    std::string shape;

    /// Форма текстом (parseShape); ошибка разбора — с местом и тем, что подошло бы; форма без коробки или с разрывом на
    /// шве — отказ всего текста. Прежняя форма остаётся.
    std::expected<void, ShapeError> setShapeText(std::string_view text) {
        auto parsed = parseShape(text);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        try {
            setShape(*parsed, std::string(text));
        } catch (const Lattice::ExceptionBase& error) {
            return std::unexpected(ShapeError{.message = error.what(), .begin = 0, .end = text.size()});
        }
        return {};
    }

    /// Throws as the constructor; the old shape stays then.
    void setShape(const Shape& value, std::string text = {}) {
        const Space space = spaceOf(value);
        Geometry geometry(value);
        checkPeriodicSeams(space, geometry);
        space_ = space;
        geometry_ = std::move(geometry);
        shape = std::move(text);
        ++version_;
    }

    /// The box of a shape: its bounds with Margin around them, one period centred at the origin along a repeating
    /// axis.
    static Space spaceOf(const Shape& shape) {
        using Error = Lattice::Exception<Domain>;
        const Bounds bounds = shape.bounds();
        if (bounds.empty()) throw Error("the shape holds nothing");
        const glm::vec3 period = shape.period();
        constexpr std::string_view Axes = "xyz";
        float largest = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            if (period[axis] > 0.0f) continue;
            if (!std::isfinite(bounds.min[axis]) || !std::isfinite(bounds.max[axis]))
                throw Error("the shape is open along {}: close it, or repeat it along {} with periodic(...)",
                            Axes[axis], Axes[axis]);
            largest = std::max(largest, bounds.max[axis] - bounds.min[axis]);
        }
        const float margin = Margin * largest;
        glm::vec3 origin, size;
        for (int axis = 0; axis < 3; ++axis) {
            origin[axis] = period[axis] > 0.0f ? -period[axis] * 0.5f : bounds.min[axis] - margin;
            size[axis] = period[axis] > 0.0f ? period[axis] : bounds.max[axis] - bounds.min[axis] + 2.0f * margin;
        }
        return Space(origin, size, glm::greaterThan(period, glm::vec3(0.0f)));
    }

    const Space& space() const noexcept { return space_; }
    const Geometry& geometry() const noexcept { return geometry_; }
    uint64_t version() const noexcept { return version_; }

private:
    Space space_;
    Geometry geometry_;
    uint64_t version_ = 1;
};

}
