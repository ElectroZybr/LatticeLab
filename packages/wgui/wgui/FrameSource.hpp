#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

// Frames for an area of a page — the layer under a window or a panel: a package that draws them declares an
// implementation in its catalog, and Wgui keeps one node per open stream, named after the area, under its panel or
// under Wgui for a window. Host thread only.
class FrameSourceAPI {
public:
    struct Frame {
        std::span<const std::byte> pixels; // rows of BGRA8, tightly packed; empty — no frame
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t number = 0;
    };

    virtual ~FrameSourceAPI() = default;

    // Size of the area in device pixels.
    virtual void resize(uint32_t width, uint32_t height) = 0;
    // The cursor over the area in device pixels.
    virtual void pointer(float x, float y) = 0;
    // Once per tick of the frame loop, after input: the frame drawn on an earlier tick, once it is read back (empty
    // pixels — none yet), valid until the next call; `draw` — draw the next one now.
    virtual Frame tick(bool draw) = 0;
};
