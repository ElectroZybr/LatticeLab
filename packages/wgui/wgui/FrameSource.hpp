#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

// Frames for an area of a page — the layer under a window or a panel: a package that draws them declares an
// implementation in its catalog, and Wgui keeps one node per open stream, named after the area, under its panel or
// under Wgui for a window. Host thread only.
class FrameSourceAPI {
public:
    // A frame in a GPU buffer the page imports without a copy (on Linux a dmabuf). The source owns the handle and
    // keeps the buffer for the page until released(); buffers of one generation are one size and come back.
    struct SharedBuffer {
        std::intptr_t handle = -1; // dmabuf fd; -1 — the frame is in pixels
        uint32_t buffer = 0;       // the buffer within the source, unique for its life
        uint32_t generation = 0;   // a new one on resize: buffers of older generations are gone
        uint32_t stride = 0;
        uint32_t offset = 0;
        uint64_t modifier = 0; // DRM format modifier; the format is BGRA8
    };

    struct Frame {
        std::span<const std::byte> pixels; // rows of BGRA8, tightly packed; empty — no frame (unless shared)
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t number = 0;
        SharedBuffer shared; // instead of pixels, after share(true)
        bool contain = false;
    };

    virtual ~FrameSourceAPI() = default;

    // Size of the area in device pixels.
    virtual void resize(uint32_t width, uint32_t height) = 0;
    // The cursor over the area in device pixels.
    virtual void pointer(float x, float y) = 0;
    // Once per tick of the frame loop, after input: the frame drawn on an earlier tick, once it is read back (empty
    // pixels — none yet), valid until the next call; `draw` — draw the next one now.
    virtual Frame tick(bool draw) = 0;

    // The page takes shared buffers: the source hands them instead of pixels when it can. Returns whether it will.
    virtual bool share(bool /*enable*/) { return false; }
    // The page no longer shows a shared buffer: the source may draw into it again.
    virtual void released(uint32_t /*buffer*/) {}
};
