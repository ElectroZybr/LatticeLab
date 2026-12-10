#pragma once

#include <boundaries/Program.hpp>
#include <boundaries/Space.hpp>
#include <geometry/ShapeSource.hpp>

namespace Boundaries {

using Published = ::Geometry::PublishedShape;

/// A simulation's boundaries as its readers see them: a Dataset of Published blocks,
/// a new version when the box or the shape changes.
struct BoundarySourceAPI : ::Geometry::ShapeSourceAPI {
    virtual ~BoundarySourceAPI() = default;
    virtual Transfer::Source& boundaries() = 0;
    Transfer::Source& shape() override { return boundaries(); }
};

}
