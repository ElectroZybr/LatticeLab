#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "FrameSource.hpp"

namespace Wgui {

// Frames in shared GPU buffers for the main process of Electron: a handle cannot travel in a WebSocket message, so
// they go over a local socket next to it, each frame with its own copy of the buffer's handle (the peer closes it
// with the import and keeps none); the peer says which buffers the page gave back. One peer, which proves itself with
// the token of the page. Host thread only.
class HandleChannel final {
public:
    explicit HandleChannel(std::string token);
    ~HandleChannel();
    HandleChannel(const HandleChannel&) = delete;
    HandleChannel& operator=(const HandleChannel&) = delete;

    // Where the peer connects (WGUI_HANDLES); empty — no such channel on this OS.
    const std::string& address() const noexcept;
    bool connected() const noexcept;

    struct Released {
        uint32_t stream = 0;
        uint32_t buffer = 0;
    };
    // Accept the peer, read what it gave back; non-blocking.
    std::vector<Released> poll();
    // A frame of a stream in a shared buffer; false when the peer is gone or cannot take it now.
    bool send(uint32_t stream, const FrameSourceAPI::Frame& frame);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
