#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include <transfer/Source.hpp>

#include "Program.hpp"
#include "Space.hpp"

namespace Boundaries {

/// Boundaries as published data: one block with the box of the space and the geometry
/// program. Readers decode it in host memory; a new shape may change its size.
struct Published {
    static constexpr uint64_t Schema = 0x426f756e64617279; // "Boundary"

    static uint64_t bytes(const Program& program);
    /// Writes `space` and `program` into `out` of bytes(program) bytes.
    static void encode(std::span<std::byte> out, const Space& space, const Program& program);
    /// Reads a block written by encode(); a malformed block is an exception.
    static Published decode(std::span<const std::byte> in);

    Space space;
    Program program;
};

/// A simulation's boundaries as its readers see them: a Dataset of Published blocks,
/// a new version when the box or the shape changes.
struct BoundarySourceAPI {
    virtual ~BoundarySourceAPI() = default;
    virtual Transfer::Source& boundaries() = 0;
};

}
