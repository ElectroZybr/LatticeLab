#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <graphics/FrameCapture.hpp>

namespace Capture {

/// True for supported video container extensions (.mp4, .mkv, .webm, .mov, .gif), case-insensitive.
bool isSupportedVideoExtension(std::string_view extension) noexcept;

/// Lowercase ASCII extension (including leading '.'), or empty if none.
std::string normalizedVideoExtension(const std::filesystem::path& path);

/// Optional availability probe for external `ffmpeg` executable.
std::optional<std::filesystem::path> findFfmpegExecutable();

struct VideoConfig {
    std::filesystem::path path;
    uint32_t width = 1920;
    uint32_t height = 1080;
    double fps = 60.0;
    PixelFormat pixelFormat = PixelFormat::BGRA8;
    std::string codec = "auto";
    int crf = 18;
    std::string preset = "veryfast";
    size_t maxQueuedFrames = 8;
};

struct VideoSummary {
    std::string path;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t frames = 0;
    uint64_t dropped = 0;
    double elapsedSeconds = 0.0;
};

/// Validates `config` and constructs the `ffmpeg` CLI argument vector (exposed for tests).
std::vector<std::string> buildFfmpegArgs(const VideoConfig& config);

/// Streams raw RGBA8/BGRA8 frames asynchronously to an external `ffmpeg` process via stdin pipe.
class VideoRecorder final {
public:
    explicit VideoRecorder(VideoConfig config);
    ~VideoRecorder();

    VideoRecorder(const VideoRecorder&) = delete;
    VideoRecorder& operator=(const VideoRecorder&) = delete;

    /// Queues a packed frame (`width * height * 4` bytes) for encoding.
    /// If `blockIfFull` is true, waits for queue space; otherwise drops the frame and increments droppedFrames().
    /// Optional `recycle` receives the consumed vector after its bytes are written to `ffmpeg`.
    bool enqueue(std::vector<uint8_t>&& frame, bool blockIfFull,
                 std::function<void(std::vector<uint8_t>&&)> recycle = {});

    /// Drains queued frames, closes ffmpeg stdin, waits for exit, and returns summary (throws on ffmpeg failure).
    VideoSummary stop();

    bool active() const noexcept;
    bool failed() const noexcept;
    std::string failureMessage() const;
    uint64_t writtenFrames() const noexcept;
    uint64_t droppedFrames() const noexcept;
    double elapsedSeconds() const noexcept;
    const VideoConfig& config() const noexcept { return config_; }

private:
    struct Impl;
    VideoConfig config_;
    std::unique_ptr<Impl> impl_;
};

}
