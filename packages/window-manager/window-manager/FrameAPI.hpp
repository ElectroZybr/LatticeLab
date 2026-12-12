#pragma once

#include <span>

#include "WindowEvent.hpp"

/// Something the window loop advances once per frame (renderers, UI stages).
class FrameAPI {
public:
    virtual ~FrameAPI() = default;

    /// Consume UI events for this window and report which event kinds were absorbed.
    virtual InputCapture processEvents(std::span<const WindowEvent> events) {
        (void)events;
        return {};
    }

    virtual void frame(float dt) = 0;
};
