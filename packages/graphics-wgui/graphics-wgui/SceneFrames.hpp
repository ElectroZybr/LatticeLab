#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include <graphics/Render.hpp>
#include <wgpu/Device.hpp>
#include <wgui/FrameSource.hpp>

#include "SharedRing.hpp"

/// Frames of a viewport for a page, one per tick of the frame loop: drawn into a texture and read back without
/// waiting for the GPU, so a frame drawn on one tick is handed out on a later one. One frame is in flight at a time.
/// When the page takes shared buffers (share), the texture is copied into one on the GPU instead and nothing is read
/// back. Host thread only.
class SceneFrames final : public FrameSourceAPI {
public:
    SceneFrames(Wgpu::Device& device, Viewport& viewport);

    void resize(uint32_t width, uint32_t height) override;
    void pointer(float x, float y) override;
    Frame tick(bool draw) override;
    bool share(bool enable) override;
    void released(uint32_t buffer) override;

    /// No readback in flight: the GPU no longer writes into this object.
    bool idle() const;

    std::string delivery = "shared"; // shared: in GPU buffers when the page and the OS can, else copied; copy: copied
    int64_t drawn = 0;               // frames read back or shared
    double frameMs = 0;              // the last one: from drawing to its pixels on the host
    double fps = 0;                  // rolling rate over the last 250 ms of handed frames

private:
    using Clock = std::chrono::steady_clock;

    void draw(Clock::time_point now);
    Frame tickShared(bool draw);
    bool sharing();
    void switchPath(bool shared);
    void syncTargetSize();
    void count(Clock::time_point now);
    void finish(); // wait for the readback in flight

    Wgpu::Device& device_;
    Viewport& viewport_;
    Render render_;
    TextureTarget* target_;
    std::unique_ptr<Wgpu::Buffer> staging_;
    std::unique_ptr<SharedRing> ring_; // while frames are shared
    bool offered_ = false;             // the page takes shared buffers
    bool shared_ = false;              // the path of the last tick
    bool unshareable_ = false;         // the OS or the device gave no shared buffers: not tried again
    bool locked_ = false;              // target size follows ViewportCapture::size while active
    std::vector<std::byte> pixels_;
    glm::uvec2 areaSize_{};
    glm::uvec2 size_{};
    bool inFlight_ = false;
    bool ready_ = false;
    uint64_t epoch_ = 0; // frames drawn before the last resize are dropped
    bool fresh_ = false; // no frame handed since the last resize
    bool everHanded_ = false;
    std::deque<Clock::time_point> handed_;
};
