#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <geometry/Field.hpp>
#include <geometry/Shape.hpp>
#include <geometry/ShapeText.hpp>
#include <geometry/Space.hpp>
#include <lattice-tools/Exception.hpp>

#include "Checks.hpp"

namespace Boundaries {

/// The region of a simulation: the SDF shape of its vessel, with the text it was written as (Geometry::parseShape),
/// and the box it lives in — not set apart, but the bounds of the shape with a margin, one period along an axis it
/// repeats along. `version` grows with every change, so readers (the walls, the rendering) rebuild what they made from
/// it.
class Domain final {
public:
    static constexpr std::string_view DefaultShape = "cube(10)";
    /// Room the box leaves around a bounded shape, a share of its largest side: the walls are meshed with cells on
    /// both sides of them.
    static constexpr float Margin = 0.05f;

    Domain() : Domain(*Geometry::parseShape(DefaultShape), std::string(DefaultShape)) {}

    /// Throws when the shape holds nothing, is open along an axis it does not repeat along, or tears at its seam.
    explicit Domain(const Geometry::Shape& shape, std::string text = {})
        : shape(std::move(text)), space_(spaceOf(shape)), geometry_(shape) {
        checkPeriodicSeams(space_, geometry_);
    }

    /// The shape as the param shows it; change it with the setters.
    std::string shape;

    /// Форма текстом (parseShape); ошибка разбора — с местом и тем, что подошло бы; форма без коробки или с разрывом на
    /// шве — отказ всего текста. Прежняя форма остаётся.
    std::expected<void, Geometry::ShapeError> setShapeText(std::string_view text) {
        auto parsed = Geometry::parseShape(text);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        try {
            setShape(*parsed, std::string(text));
        } catch (const Lattice::ExceptionBase& error) {
            return std::unexpected(Geometry::ShapeError{.message = error.what(), .begin = 0, .end = text.size()});
        }
        return {};
    }

    /// Throws as the constructor; the old shape stays then.
    void setShape(const Geometry::Shape& value, std::string text = {}) {
        const Geometry::Space space = spaceOf(value);
        Geometry::Field geometry(value);
        checkPeriodicSeams(space, geometry);
        space_ = space;
        geometry_ = std::move(geometry);
        shape = std::move(text);
        ++version_;
    }

    /// The box of a shape: its bounds with Margin around them, one period centred at the origin along a repeating
    /// axis.
    static Geometry::Space spaceOf(const Geometry::Shape& shape) { return Geometry::spaceOf(shape, Margin); }

    const Geometry::Space& space() const noexcept { return space_; }
    const Geometry::Field& geometry() const noexcept { return geometry_; }
    uint64_t version() const noexcept { return version_; }

private:
    Geometry::Space space_;
    Geometry::Field geometry_;
    uint64_t version_ = 1;
};

} // namespace Boundaries
