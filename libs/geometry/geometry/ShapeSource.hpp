#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include <transfer/Source.hpp>

#include "Program.hpp"
#include "Space.hpp"

namespace Geometry {

/// Shape as published data: one block with the box of the space and the geometry
/// program. Readers decode it in host memory; a new shape may change its size.
struct PublishedShape {
    static constexpr uint64_t Schema = 0x426f756e64617279; // "Boundary"

    static uint64_t bytes(const Program& program);
    /// Writes `space` and `program` into `out` of bytes(program) bytes.
    static void encode(std::span<std::byte> out, const Space& space, const Program& program);
    /// Reads a block written by encode(); a malformed block is an exception.
    static PublishedShape decode(std::span<const std::byte> in);

    Space space;
    Program program;
};

/// A published CSG/SDF shape as its readers see it: a Dataset of PublishedShape blocks,
/// a new version when the box or the shape changes.
struct ShapeSourceAPI {
    virtual ~ShapeSourceAPI() = default;
    virtual Transfer::Source& shape() = 0;
};

}
