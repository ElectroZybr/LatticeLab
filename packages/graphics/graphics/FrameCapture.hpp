#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <wgpu/CommandList.hpp>
#include <wgpu/Resources.hpp>

#include "FrameTarget.hpp"
#include "Scene.hpp"
#include "objects/Camera.hpp"

/// Native GPU byte order of a captured frame.
enum class PixelFormat { RGBA8, BGRA8 };

/// Tightly packed 4-byte-per-pixel frame in its native GPU color order (RGBA8 or BGRA8).
struct RawFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    PixelFormat format = PixelFormat::RGBA8;
    std::vector<uint8_t> pixels;
};

/// Offscreen rendered frame in tightly packed RGBA8 byte order (width * height * 4 bytes).
struct CapturedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};

/// Reusable GPU frame capturer with double-buffered staging readback (2 slots).
/// Supports both standalone offscreen rendering (submit) and tapping an existing
/// TextureTarget inside Render::frame() (copyFrom + beginReadback). Host thread only.
class FrameCapturer final {
public:
    explicit FrameCapturer(Scene& scene);
    ~FrameCapturer();
    FrameCapturer(const FrameCapturer&) = delete;
    FrameCapturer& operator=(const FrameCapturer&) = delete;

    PixelFormat pixelFormat() const noexcept;

    /// Renders `scene` through `camera` into a reused TextureTarget/depth/Viewport and starts async readback.
    /// Returns false if all staging slots are currently busy.
    bool submit(Scene& scene, Camera& camera, uint32_t width, uint32_t height);

    /// Records copyTexture into an active CommandList (called from ViewportCapture::onFrame before submit).
    /// Returns false if all staging slots are currently busy or texture dimensions are zero.
    bool copyFrom(Wgpu::CommandList& commands, Wgpu::Texture& texture);

    /// Starts mapReadAsync for the slot recorded by the preceding copyFrom() (called from onSubmitted).
    void beginReadback();

    /// Non-blocking poll: returns the oldest completed frame in FIFO order, or nullopt if none is ready.
    std::optional<RawFrame> poll();

    /// Waits for all in-flight GPU readbacks and returns remaining frames in FIFO order.
    std::vector<RawFrame> drain();

    /// True when no GPU readback callbacks are pending or queued to start.
    bool idle() const;

    /// Returns an unused pixel buffer so steady-state recording avoids repeated heap allocations.
    void recycle(std::vector<uint8_t>&& buffer);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Renders `scene` through `camera` into an offscreen texture of `width` x `height`
/// and reads back tightly packed RGBA8 pixels. Pure GPU render/readback; no file I/O.
CapturedFrame captureFrame(Scene& scene, Camera& camera, uint32_t width, uint32_t height);
