#include "VideoRecorder.hpp"
#include "platform/PipeProcess.hpp"

#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace Capture {
namespace {

constexpr uint32_t MaxVideoDimension = 16384;

std::string toLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool requiresEvenDimensions(const std::string& codec) {
    return codec == "libx264" || codec == "libx265" || codec == "libvpx-vp9" || codec.ends_with("_nvenc");
}

}

bool isSupportedVideoExtension(std::string_view extension) noexcept {
    const std::string lower = toLowerAscii(extension);
    return lower == ".mp4" || lower == ".mkv" || lower == ".webm" || lower == ".mov" || lower == ".gif";
}

std::string normalizedVideoExtension(const std::filesystem::path& path) {
    const auto u8 = path.extension().u8string();
    return toLowerAscii(std::string(u8.begin(), u8.end()));
}

std::optional<std::filesystem::path> findFfmpegExecutable() { return Platform::findFfmpeg(); }

std::vector<std::string> buildFfmpegArgs(const VideoConfig& config) {
    if (config.path.empty()) throw std::invalid_argument("Video path cannot be empty");
    const std::string ext = normalizedVideoExtension(config.path);
    if (!isSupportedVideoExtension(ext)) {
        throw std::invalid_argument(
            std::format("Unsupported video extension '{}'; supported formats: .mp4, .mkv, .webm, .mov, .gif", ext));
    }
    if (config.width == 0 || config.height == 0 || config.width > MaxVideoDimension ||
        config.height > MaxVideoDimension) {
        throw std::invalid_argument(std::format("Video dimensions must be within 1..{} (got {}x{})", MaxVideoDimension,
                                                config.width, config.height));
    }
    if (!std::isfinite(config.fps) || config.fps <= 0.0 || config.fps > 1000.0) {
        throw std::invalid_argument(std::format("Video fps must be within (0, 1000] (got {})", config.fps));
    }
    if (config.crf < 0 || config.crf > 51) {
        throw std::invalid_argument(std::format("Video CRF must be within 0..51 (got {})", config.crf));
    }

    std::string codec = config.codec;
    if (codec.empty() || codec == "auto") {
        if (ext == ".gif")
            codec = "gif";
        else if (ext == ".webm")
            codec = "libvpx-vp9";
        else
            codec = "libx264";
    }

    if (requiresEvenDimensions(codec) && ((config.width & 1u) != 0 || (config.height & 1u) != 0)) {
        throw std::invalid_argument(std::format("Codec '{}' (yuv420p) requires even dimensions, got {}x{}", codec,
                                                config.width, config.height));
    }

    const auto u8 = config.path.u8string();
    const std::string outputFile(u8.begin(), u8.end());

    std::vector<std::string> args{
        "-y",          "-hide_banner",
        "-loglevel",   "error",
        "-f",          "rawvideo",
        "-pix_fmt",    config.pixelFormat == PixelFormat::BGRA8 ? "bgra" : "rgba",
        "-video_size", std::format("{}x{}", config.width, config.height),
        "-framerate",  std::format("{:.6g}", config.fps),
        "-i",          "pipe:0",
    };

    if (codec == "gif") {
        args.push_back("-vf");
        args.push_back("split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse");
    } else if (codec == "libx264" || codec == "libx265") {
        args.push_back("-c:v");
        args.push_back(codec);
        args.push_back("-preset");
        args.push_back(config.preset.empty() ? "veryfast" : config.preset);
        args.push_back("-crf");
        args.push_back(std::to_string(config.crf));
        args.push_back("-pix_fmt");
        args.push_back("yuv420p");
    } else if (codec == "libvpx-vp9") {
        args.push_back("-c:v");
        args.push_back("libvpx-vp9");
        args.push_back("-crf");
        args.push_back(std::to_string(config.crf));
        args.push_back("-b:v");
        args.push_back("0");
        args.push_back("-pix_fmt");
        args.push_back("yuv420p");
    } else if (codec.ends_with("_nvenc")) {
        args.push_back("-c:v");
        args.push_back(codec);
        if (config.preset.size() == 2 && config.preset[0] == 'p' &&
            std::isdigit(static_cast<unsigned char>(config.preset[1]))) {
            args.push_back("-preset");
            args.push_back(config.preset);
        }
        args.push_back("-cq");
        args.push_back(std::to_string(config.crf));
        args.push_back("-pix_fmt");
        args.push_back("yuv420p");
    } else {
        args.push_back("-c:v");
        args.push_back(codec);
        args.push_back("-pix_fmt");
        args.push_back("yuv420p");
    }

    if (ext == ".mp4" || ext == ".mov") {
        args.push_back("-movflags");
        args.push_back("+faststart");
    }
    args.push_back(outputFile);
    return args;
}

struct VideoRecorder::Impl {
    struct QueuedFrame {
        std::vector<uint8_t> bytes;
        std::function<void(std::vector<uint8_t>&&)> recycle;
    };

    using Clock = std::chrono::steady_clock;

    VideoConfig config;
    size_t expectedBytes = 0;
    std::unique_ptr<Platform::PipeProcess> process;
    Clock::time_point startedAt = Clock::now();
    std::optional<Clock::time_point> finishedAt;

    mutable std::mutex mutex;
    std::condition_variable canPush;
    std::condition_variable canPop;
    std::deque<QueuedFrame> queue;
    bool stopping = false;
    bool stopped = false;

    std::atomic<bool> active{true};
    std::atomic<bool> failed{false};
    std::atomic<uint64_t> written{0};
    std::atomic<uint64_t> dropped{0};
    std::string failure;
    std::thread writer;

    explicit Impl(VideoConfig cfg) : config(std::move(cfg)), expectedBytes(size_t(config.width) * config.height * 4) {
        const auto args = buildFfmpegArgs(config);
        const auto ffmpeg = findFfmpegExecutable();
        if (!ffmpeg) {
            throw std::runtime_error(
                "ffmpeg executable not found in PATH (set LATTICE_FFMPEG to its path to record video)");
        }
        if (const auto parent = config.path.parent_path(); !parent.empty()) std::filesystem::create_directories(parent);
        process = std::make_unique<Platform::PipeProcess>(*ffmpeg, args);
        writer = std::thread([this] { writerLoop(); });
    }

    ~Impl() {
        try {
            (void)stopInternal(false);
        } catch (...) {}
    }

    void writerLoop() {
        while (true) {
            QueuedFrame item;
            {
                std::unique_lock lock(mutex);
                canPop.wait(lock, [this] { return !queue.empty() || stopping; });
                if (queue.empty() && stopping) break;
                item = std::move(queue.front());
                queue.pop_front();
                canPush.notify_one();
            }

            if (!process->writeAll(item.bytes.data(), item.bytes.size())) {
                std::lock_guard lock(mutex);
                if (!failed) {
                    failed = true;
                    failure = "ffmpeg stdin write failed";
                }
                if (item.recycle) item.recycle(std::move(item.bytes));
                break;
            }
            ++written;
            if (item.recycle) item.recycle(std::move(item.bytes));
        }

        std::lock_guard lock(mutex);
        while (!queue.empty()) {
            if (queue.front().recycle) queue.front().recycle(std::move(queue.front().bytes));
            queue.pop_front();
        }
        canPush.notify_all();
    }

    VideoSummary stopInternal(bool throwOnError) {
        {
            std::lock_guard lock(mutex);
            if (stopped) {
                const auto abs = std::filesystem::absolute(config.path).lexically_normal().u8string();
                return VideoSummary{std::string(abs.begin(), abs.end()),
                                    config.width,
                                    config.height,
                                    written.load(),
                                    dropped.load(),
                                    elapsed()};
            }
            stopping = true;
        }
        canPop.notify_all();
        canPush.notify_all();
        if (writer.joinable()) writer.join();

        const int exitCode = process ? process->finish(std::chrono::seconds(30)) : -1;
        const std::string stderrText = process ? process->stderrOutput() : std::string{};

        {
            std::lock_guard lock(mutex);
            stopped = true;
            active = false;
            finishedAt = Clock::now();
            if (exitCode != 0 && !failed) {
                failed = true;
                failure = stderrText.empty() ? std::format("ffmpeg exited with code {}", exitCode)
                                             : std::format("ffmpeg exited with code {}: {}", exitCode, stderrText);
            } else if (failed && !stderrText.empty()) {
                failure += ": " + stderrText;
            }
        }

        if (throwOnError && failed.load()) throw std::runtime_error(failureMessage());

        const auto abs = std::filesystem::absolute(config.path).lexically_normal().u8string();
        return VideoSummary{std::string(abs.begin(), abs.end()),
                            config.width,
                            config.height,
                            written.load(),
                            dropped.load(),
                            elapsed()};
    }

    double elapsed() const {
        const auto end = finishedAt.value_or(Clock::now());
        return std::chrono::duration<double>(end - startedAt).count();
    }

    std::string failureMessage() const {
        std::lock_guard lock(mutex);
        return failure;
    }
};

VideoRecorder::VideoRecorder(VideoConfig config) : config_(config), impl_(std::make_unique<Impl>(std::move(config))) {}

VideoRecorder::~VideoRecorder() = default;

bool VideoRecorder::enqueue(std::vector<uint8_t>&& frame, bool blockIfFull,
                            std::function<void(std::vector<uint8_t>&&)> recycle) {
    if (frame.size() != impl_->expectedBytes) {
        throw std::invalid_argument(
            std::format("VideoRecorder expected {} frame bytes, got {}", impl_->expectedBytes, frame.size()));
    }
    const size_t limit = std::max<size_t>(1, config_.maxQueuedFrames);
    std::unique_lock lock(impl_->mutex);
    if (impl_->stopping || impl_->stopped || impl_->failed.load()) {
        if (recycle) recycle(std::move(frame));
        return false;
    }
    if (impl_->queue.size() >= limit) {
        if (!blockIfFull) {
            ++impl_->dropped;
            if (recycle) recycle(std::move(frame));
            return false;
        }
        impl_->canPush.wait(lock, [this, limit] {
            return impl_->queue.size() < limit || impl_->stopping || impl_->stopped || impl_->failed.load();
        });
        if (impl_->stopping || impl_->stopped || impl_->failed.load()) {
            if (recycle) recycle(std::move(frame));
            return false;
        }
    }
    impl_->queue.push_back({std::move(frame), std::move(recycle)});
    impl_->canPop.notify_one();
    return true;
}

VideoSummary VideoRecorder::stop() { return impl_->stopInternal(true); }

bool VideoRecorder::active() const noexcept { return impl_->active.load(); }

bool VideoRecorder::failed() const noexcept { return impl_->failed.load(); }

std::string VideoRecorder::failureMessage() const { return impl_->failureMessage(); }

uint64_t VideoRecorder::writtenFrames() const noexcept { return impl_->written.load(); }

uint64_t VideoRecorder::droppedFrames() const noexcept { return impl_->dropped.load(); }

double VideoRecorder::elapsedSeconds() const noexcept { return impl_->elapsed(); }

}
