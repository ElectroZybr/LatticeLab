#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/Composition.hpp>
#include <capture/ImageWriter.hpp>
#include <capture/VideoRecorder.hpp>
#include <graphics/FrameCapture.hpp>
#include <graphics/Scene.hpp>
#include <graphics/Viewport.hpp>
#include <graphics/objects/Camera.hpp>
#include <lattice-messages/Messages.hpp>

namespace {

constexpr int64_t DefaultWidth = 1920;
constexpr int64_t DefaultHeight = 1080;
constexpr int64_t MaxDimension = 16384;

struct CameraEntry {
    std::string name;
    Camera* camera = nullptr;
};

struct ViewportEntry {
    std::string path;
    std::string name;
    std::string parentName;
    Viewport* viewport = nullptr;
};

std::string joinNames(const std::vector<std::string>& names) {
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out += ", ";
        out += names[i];
    }
    return out;
}

std::string parentSegment(std::string_view path) {
    const auto last = path.rfind('/');
    if (last == std::string_view::npos || last == 0) return {};
    const auto prefix = path.substr(0, last);
    const auto prev = prefix.rfind('/');
    return std::string(prev == std::string_view::npos ? prefix : prefix.substr(prev + 1));
}

std::string timestampSuffix() {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
    {
        static std::mutex timeMutex;
        std::scoped_lock lock(timeMutex);
        if (const std::tm* tm = std::localtime(&now)) local = *tm;
    }
    return std::format("{:04d}{:02d}{:02d}_{:02d}{:02d}{:02d}", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                       local.tm_hour, local.tm_min, local.tm_sec);
}

std::filesystem::path resolveCapturePath(const std::optional<std::string>& requestedPath, std::string_view dir,
                                         std::string_view prefix, std::string_view defaultFormat) {
    if (!requestedPath || requestedPath->empty()) {
        const std::filesystem::path folder =
            dir.empty() ? std::filesystem::path("captures") : std::filesystem::path(dir);
        return folder / std::format("{}_{}.{}", prefix, timestampSuffix(), defaultFormat);
    }
    std::filesystem::path out(*requestedPath);
    if (!out.has_extension()) out.replace_extension("." + std::string(defaultFormat));
    return out;
}

Camera& resolveCamera(const std::vector<CameraEntry>& cameras, const std::vector<ViewportEntry>& viewports,
                      std::string_view requestedName) {
    if (cameras.empty()) throw std::runtime_error("Scene has no cameras");

    std::vector<std::string> names;
    names.reserve(cameras.size());
    for (const auto& entry : cameras) names.push_back(entry.name);

    if (!requestedName.empty()) {
        for (const auto& entry : cameras)
            if (entry.name == requestedName) return *entry.camera;
        throw std::invalid_argument(std::format("Unknown camera '{}'; available: {}", requestedName, joinNames(names)));
    }

    if (cameras.size() == 1) return *cameras.front().camera;

    std::vector<Camera*> viewportCameras;
    for (const auto& entry : viewports) {
        Camera* cam = entry.viewport ? entry.viewport->camera() : nullptr;
        if (cam && std::ranges::find(viewportCameras, cam) == viewportCameras.end()) viewportCameras.push_back(cam);
    }
    if (viewportCameras.size() == 1) return *viewportCameras.front();

    throw std::invalid_argument(std::format("Multiple cameras in scene ({}); specify camera name", joinNames(names)));
}

Viewport* resolveViewport(const std::vector<ViewportEntry>& viewports, std::string_view requestedName) {
    if (viewports.empty()) throw std::runtime_error("No active Viewport in scene to synchronize with");

    std::vector<std::string> names;
    names.reserve(viewports.size());
    for (const auto& entry : viewports) names.push_back(entry.path);

    if (!requestedName.empty()) {
        for (const auto& entry : viewports)
            if (entry.path == requestedName) return entry.viewport;

        std::vector<const ViewportEntry*> shortMatches;
        for (const auto& entry : viewports)
            if (entry.name == requestedName || entry.parentName == requestedName) shortMatches.push_back(&entry);

        if (shortMatches.size() == 1) return shortMatches.front()->viewport;
        if (shortMatches.size() > 1) {
            std::vector<std::string> ambiguous;
            ambiguous.reserve(shortMatches.size());
            for (const auto* entry : shortMatches) ambiguous.push_back(entry->path);
            throw std::invalid_argument(
                std::format("Ambiguous viewport '{}': {}", requestedName, joinNames(ambiguous)));
        }
        throw std::invalid_argument(
            std::format("Unknown viewport '{}'; available: {}", requestedName, joinNames(names)));
    }

    if (viewports.size() == 1) return viewports.front().viewport;

    throw std::invalid_argument(
        std::format("Multiple viewports in scene ({}); specify viewport name", joinNames(names)));
}

} // namespace

namespace Capture {

class Image final {
public:
    explicit Image(Scene& scene) : scene_(scene) {}

    Scene& scene() noexcept { return scene_; }
    void setTargets(std::vector<CameraEntry> cameras, std::vector<ViewportEntry> viewports) {
        cameras_ = std::move(cameras);
        viewports_ = std::move(viewports);
    }

    int64_t width = DefaultWidth;
    int64_t height = DefaultHeight;
    std::string format = "png";
    int64_t quality = 92;
    std::string camera;
    std::string dir = "captures";

    std::string save(std::optional<std::string> pathOpt, std::optional<int64_t> widthOpt,
                     std::optional<int64_t> heightOpt, std::optional<std::string> cameraOpt) {
        const std::filesystem::path outputPath = resolveCapturePath(pathOpt, dir, "scene", format);
        const std::string ext = Capture::normalizedImageExtension(outputPath);
        if (!Capture::isSupportedImageExtension(ext)) {
            throw std::invalid_argument(
                std::format("Unsupported image extension '{}'; supported formats: .png, .jpg, .jpeg, .bmp, .tga", ext));
        }

        const int64_t w = widthOpt.value_or(width);
        const int64_t h = heightOpt.value_or(height);
        if (w < 1 || w > MaxDimension || h < 1 || h > MaxDimension) {
            throw std::invalid_argument(
                std::format("Capture dimensions must be within 1..{} (got {}x{})", MaxDimension, w, h));
        }

        const std::string effectiveCamera = (cameraOpt && !cameraOpt->empty()) ? *cameraOpt : camera;
        Camera& cam = resolveCamera(cameras_, viewports_, effectiveCamera);

        const CapturedFrame frame = captureFrame(scene_, cam, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        Capture::writeImage(outputPath, frame.width, frame.height, frame.rgba, static_cast<int>(quality));

        const auto abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
        return std::format("Saved {}x{} to {}", frame.width, frame.height, std::string(abs.begin(), abs.end()));
    }

private:
    Scene& scene_;
    std::vector<CameraEntry> cameras_;
    std::vector<ViewportEntry> viewports_;
};

class Video final {
public:
    using Clock = std::chrono::steady_clock;

    Video(Scene& scene, ExportsView exports) : scene_(scene), exports_(exports) {}

    ~Video() { retire(); }

    Scene& scene() noexcept { return scene_; }

    void setTargets(std::vector<CameraEntry> cameras, std::vector<ViewportEntry> viewports) {
        cameras_ = std::move(cameras);
        viewports_ = std::move(viewports);
        if (recording && sessionSync_ == "viewport" && activeViewport_) {
            const bool alive = std::ranges::any_of(
                viewports_, [&](const ViewportEntry& entry) { return entry.viewport == activeViewport_; });
            if (!alive) {
                (void)finalize(false);
                Lattice::Message::warning("Capture", "Video recording stopped because synced viewport was removed");
            }
        }
    }

    int64_t width = DefaultWidth;
    int64_t height = DefaultHeight;
    double fps = 60.0;
    std::string format = "mp4";
    std::string codec = "auto";
    int64_t crf = 18;
    std::string preset = "veryfast";
    std::string camera;
    std::string dir = "captures";
    std::string mode = "realtime";
    std::string sync = "off";
    std::string viewport;
    double clock = 0.0;
    double interval = 0.0;

    bool recording = false;
    int64_t frames = 0;
    int64_t dropped = 0;
    double elapsed_s = 0.0;

    Lattice::Revision recordingRev;
    Lattice::Revision framesRev;
    Lattice::Revision droppedRev;
    Lattice::Revision elapsedRev;

    void bindClock(Lattice::ExportId clockId) noexcept { clockId_ = clockId; }

    Lattice::ParamResult setClock(const double& value) {
        if (!std::isfinite(value)) return Lattice::reject(Lattice::ParamError::Invalid, "clock must be finite");
        clock = value;
        if (recording && sessionMode_ == "realtime" && clockLinked_ && !capturingHostStep_) {
            if (value + 1e-12 >= nextClock_) {
                if (sessionSync_ == "viewport") {
                    viewportCaptureDue_ = true;
                    pendingViewportClock_ = value;
                } else {
                    captureHostClockStep(value);
                }
            }
        }
        return {};
    }

    std::string start(std::optional<std::string> pathOpt, std::optional<int64_t> widthOpt,
                      std::optional<int64_t> heightOpt, std::optional<double> fpsOpt) {
        if (recording) throw std::runtime_error("Video recording is already in progress");

        const std::filesystem::path outputPath = resolveCapturePath(pathOpt, dir, "video", format);
        const int64_t w = widthOpt.value_or(width);
        const int64_t h = heightOpt.value_or(height);
        const double rate = fpsOpt.value_or(fps);

        if (w < 2 || w > MaxDimension || h < 2 || h > MaxDimension) {
            throw std::invalid_argument(
                std::format("Video dimensions must be within 2..{} (got {}x{})", MaxDimension, w, h));
        }
        if (rate < 1.0 || rate > 240.0) {
            throw std::invalid_argument(std::format("Video fps must be within 1..240 (got {})", rate));
        }
        if (mode != "realtime" && mode != "manual") {
            throw std::invalid_argument(std::format("Unsupported recording mode '{}'", mode));
        }
        if (sync != "off" && sync != "viewport") {
            throw std::invalid_argument(std::format("Unsupported sync mode '{}'", sync));
        }
        if (mode == "manual" && sync == "viewport") {
            throw std::invalid_argument(
                "sync = viewport is only used with mode = realtime; manual mode renders on demand");
        }

        const Lattice::ExportLink* clockLink = clockId_ != Lattice::InvalidExportId ? exports_.link(clockId_) : nullptr;
        if (clockLink && clockLink->target == Lattice::InvalidExportId) {
            throw std::runtime_error(std::format("Clock link '{}' is broken", clockLink->name));
        }

        auto capturer = std::make_unique<FrameCapturer>(scene_);
        Capture::VideoConfig cfg{
            .path = outputPath,
            .width = static_cast<uint32_t>(w),
            .height = static_cast<uint32_t>(h),
            .fps = rate,
            .pixelFormat = capturer->pixelFormat(),
            .codec = codec,
            .crf = static_cast<int>(crf),
            .preset = preset,
        };

        auto recorder = std::make_unique<Capture::VideoRecorder>(cfg);

        sessionWidth_ = cfg.width;
        sessionHeight_ = cfg.height;
        sessionFps_ = rate;
        sessionMode_ = mode;
        sessionSync_ = sync;
        sessionCamera_ = camera;
        clockLinked_ = (sessionMode_ == "realtime" && clockLink != nullptr);
        nextFrameTime_ = Clock::now();
        syncDropped_ = 0;
        copiedThisFrame_ = false;
        viewportCaptureDue_ = false;
        pendingViewportClock_ = 0.0;
        activeViewport_ = nullptr;

        if (sessionSync_ == "viewport") {
            Viewport* vp = resolveViewport(viewports_, viewport);
            auto tap = std::make_shared<ViewportCapture>();
            tap->size = glm::uvec2{sessionWidth_, sessionHeight_};
            tap->onFrame = [this](Wgpu::CommandList& commands, Wgpu::Texture& texture) {
                onViewportFrame(commands, texture);
            };
            tap->onSubmitted = [this] { onViewportSubmitted(); };
            vp->setCapture(tap);
            activeViewport_ = vp;
            tap_ = std::move(tap);
        }

        capturer_ = std::move(capturer);
        recorder_ = std::move(recorder);
        recording = true;
        frames = 0;
        dropped = 0;
        elapsed_s = 0.0;

        if (clockLinked_) {
            nextClock_ = clock;
            if (sessionSync_ == "off") {
                try {
                    Camera& cam = resolveCamera(cameras_, viewports_, sessionCamera_);
                    captureStrictFrame(cam);
                    advanceClockThreshold(clock);
                } catch (...) {
                    (void)finalize(false);
                    throw;
                }
            } else {
                viewportCaptureDue_ = true;
                pendingViewportClock_ = clock;
                advanceClockThreshold(clock);
            }
        }

        updateCounters(true);

        const auto abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
        return std::format("Recording {}x{} @ {:.3g} fps to {} (mode={}, sync={}{})", sessionWidth_, sessionHeight_,
                           rate, std::string(abs.begin(), abs.end()), sessionMode_, sessionSync_,
                           clockLinked_ ? ", clock=linked" : "");
    }

    std::string captureSingleFrame() {
        if (!recording || !capturer_ || !recorder_) throw std::runtime_error("Video recording is not active");

        Camera& cam = resolveCamera(cameras_, viewports_, sessionCamera_);
        captureStrictFrame(cam);
        for (auto& frame : capturer_->drain()) enqueueFrame(std::move(frame), true);
        updateCounters();
        return std::format("Captured frame {}", frames);
    }

    std::string stop() {
        if (!recording || !recorder_) throw std::runtime_error("Video recording is not active");
        const auto summary = finalize(true);
        return std::format("Saved {} frames ({}x{}, dropped {}) to {}", summary.frames, summary.width, summary.height,
                           summary.dropped, summary.path);
    }

    void maintain() {
        if (!recording || !recorder_ || !capturer_) return;

        flushReadyFrames(false);
        updateCounters();

        if (recorder_->failed()) {
            const std::string err = recorder_->failureMessage();
            (void)finalize(false);
            Lattice::Message::warning("Capture", "Video recording stopped after ffmpeg error: {}", err);
            return;
        }

        if (sessionSync_ == "viewport" || sessionMode_ != "realtime" || clockLinked_) return;

        const auto now = Clock::now();
        if (now + std::chrono::microseconds(500) < nextFrameTime_) return;

        try {
            Camera& cam = resolveCamera(cameras_, viewports_, sessionCamera_);
            if (capturer_->submit(scene_, cam, sessionWidth_, sessionHeight_)) {
                advanceSchedule(now);
            } else {
                ++syncDropped_;
                advanceSchedule(now);
                updateCounters();
            }
        } catch (const std::exception& error) {
            (void)finalize(false);
            Lattice::Message::warning("Capture", "Video recording stopped: {}", error.what());
        }
    }

    void retire() {
        if (!recording) return;
        try {
            (void)finalize(false);
        } catch (...) {}
    }

private:
    double effectiveInterval() const noexcept {
        if (interval > 0.0 && std::isfinite(interval)) return std::max(interval, 1e-9);
        return clockLinked_ ? 1.0 : (1.0 / sessionFps_);
    }

    void advanceClockThreshold(double captured) {
        const double step = effectiveInterval();
        nextClock_ += step;
        if (nextClock_ <= captured + 1e-12) nextClock_ = captured + step;
    }

    void captureStrictFrame(Camera& cam) {
        flushReadyFrames(true);
        if (!capturer_->submit(scene_, cam, sessionWidth_, sessionHeight_)) {
            for (auto& frame : capturer_->drain()) enqueueFrame(std::move(frame), true);
            if (!capturer_->submit(scene_, cam, sessionWidth_, sessionHeight_)) {
                throw std::runtime_error("GPU capturer staging buffers remained busy");
            }
        }
    }

    void captureHostClockStep(double value) {
        capturingHostStep_ = true;
        struct Reset {
            bool& flag;
            ~Reset() { flag = false; }
        } reset{capturingHostStep_};
        try {
            Camera& cam = resolveCamera(cameras_, viewports_, sessionCamera_);
            captureStrictFrame(cam);
            advanceClockThreshold(value);
            updateCounters();
        } catch (const std::exception& error) {
            (void)finalize(false);
            Lattice::Message::warning("Capture", "Video recording stopped: {}", error.what());
        }
    }

    void onViewportFrame(Wgpu::CommandList& commands, Wgpu::Texture& texture) {
        copiedThisFrame_ = false;
        if (!recording || !capturer_ || !recorder_) return;
        if (texture.width() != sessionWidth_ || texture.height() != sessionHeight_) return;

        if (clockLinked_) {
            if (!viewportCaptureDue_) return;
            if (!capturer_->copyFrom(commands, texture)) {
                flushReadyFrames(true);
                for (auto& remaining : capturer_->drain()) enqueueFrame(std::move(remaining), true);
                copiedThisFrame_ = capturer_->copyFrom(commands, texture);
                if (!copiedThisFrame_) {
                    ++syncDropped_;
                    updateCounters();
                }
            } else {
                copiedThisFrame_ = true;
            }
            if (copiedThisFrame_) {
                advanceClockThreshold(pendingViewportClock_);
                viewportCaptureDue_ = false;
            }
            return;
        }

        const auto now = Clock::now();
        if (now + std::chrono::microseconds(500) < nextFrameTime_) return;
        copiedThisFrame_ = capturer_->copyFrom(commands, texture);
        if (!copiedThisFrame_) ++syncDropped_;
        advanceSchedule(now);
    }

    void onViewportSubmitted() {
        if (copiedThisFrame_ && capturer_) capturer_->beginReadback();
        copiedThisFrame_ = false;
    }

    void advanceSchedule(Clock::time_point now) {
        const auto period =
            std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(effectiveInterval()));
        nextFrameTime_ += period;
        if (nextFrameTime_ + period * 3 < now) nextFrameTime_ = now + period;
    }

    void enqueueFrame(RawFrame&& frame, bool blockIfFull) {
        if (!recorder_ || frame.width != sessionWidth_ || frame.height != sessionHeight_) return;
        (void)recorder_->enqueue(std::move(frame.pixels), blockIfFull, [this](std::vector<uint8_t>&& recycled) {
            if (capturer_) capturer_->recycle(std::move(recycled));
        });
    }

    void flushReadyFrames(bool blockIfFull) {
        if (!capturer_ || !recorder_) return;
        while (auto ready = capturer_->poll()) enqueueFrame(std::move(*ready), blockIfFull);
    }

    void updateCounters(bool recordingChanged = false) {
        if (recordingChanged) recordingRev.bump();
        if (!recorder_) return;
        const int64_t nextFrames = static_cast<int64_t>(recorder_->writtenFrames());
        const int64_t nextDropped = static_cast<int64_t>(recorder_->droppedFrames() + syncDropped_);
        const double nextElapsed = recorder_->elapsedSeconds();
        if (nextFrames != frames) {
            frames = nextFrames;
            framesRev.bump();
        }
        if (nextDropped != dropped) {
            dropped = nextDropped;
            droppedRev.bump();
        }
        if (nextElapsed != elapsed_s) {
            elapsed_s = nextElapsed;
            elapsedRev.bump();
        }
    }

    Capture::VideoSummary finalize(bool throwOnError) {
        activeViewport_ = nullptr;
        tap_.reset();
        copiedThisFrame_ = false;
        viewportCaptureDue_ = false;
        clockLinked_ = false;

        if (capturer_ && recorder_) {
            for (auto& remaining : capturer_->drain()) enqueueFrame(std::move(remaining), true);
        }
        Capture::VideoSummary summary{};
        if (recorder_) {
            try {
                summary = recorder_->stop();
            } catch (...) {
                updateCounters();
                recording = false;
                recordingRev.bump();
                recorder_.reset();
                capturer_.reset();
                if (throwOnError) throw;
                return summary;
            }
            summary.dropped += syncDropped_;
        }
        frames = static_cast<int64_t>(summary.frames);
        dropped = static_cast<int64_t>(summary.dropped);
        elapsed_s = summary.elapsedSeconds;
        recording = false;
        recordingRev.bump();
        framesRev.bump();
        droppedRev.bump();
        elapsedRev.bump();
        recorder_.reset();
        capturer_.reset();
        return summary;
    }

    Scene& scene_;
    ExportsView exports_;
    std::vector<CameraEntry> cameras_;
    std::vector<ViewportEntry> viewports_;

    std::unique_ptr<FrameCapturer> capturer_;
    std::unique_ptr<Capture::VideoRecorder> recorder_;
    std::shared_ptr<ViewportCapture> tap_;
    Viewport* activeViewport_ = nullptr;

    Lattice::ExportId clockId_ = Lattice::InvalidExportId;

    uint32_t sessionWidth_ = DefaultWidth;
    uint32_t sessionHeight_ = DefaultHeight;
    double sessionFps_ = 60.0;
    std::string sessionMode_;
    std::string sessionSync_;
    std::string sessionCamera_;
    Clock::time_point nextFrameTime_{};
    uint64_t syncDropped_ = 0;
    bool copiedThisFrame_ = false;
    bool clockLinked_ = false;
    bool capturingHostStep_ = false;
    bool viewportCaptureDue_ = false;
    double pendingViewportClock_ = 0.0;
    double nextClock_ = 0.0;
};

} // namespace Capture

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Capture",
    .name = "Capture",
    .description = "Offscreen scene image export (PNG, JPG, BMP, TGA) and video streaming via ffmpeg",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Graphics", .min = {1, 0, 0}}},
};

extern "C" void compose(NodeBuild root) {
    auto scene = root.mount<Scene>();
    root.candidatesFrom<Camera>(scene);

    auto image = root.emplace<Capture::Image>("", scene);
    image.param("width", &Capture::Image::width).range(int64_t{1}, MaxDimension).unit("px");
    image.param("height", &Capture::Image::height).range(int64_t{1}, MaxDimension).unit("px");
    image.param("format", &Capture::Image::format).choices({"png", "jpg", "bmp", "tga"});
    image.param("quality", &Capture::Image::quality).range(int64_t{1}, int64_t{100}).unit("%");
    image.param("camera", &Capture::Image::camera);
    image.param("dir", &Capture::Image::dir);
    image
        .action<std::optional<std::string>, std::optional<int64_t>, std::optional<int64_t>, std::optional<std::string>>(
            "save",
            [](Capture::Image& self, Lattice::ActionContext& context, std::optional<std::string> path,
               std::optional<int64_t> width, std::optional<int64_t> height, std::optional<std::string> camera) {
                context.emit(Lattice::Value{self.save(std::move(path), width, height, std::move(camera))});
            },
            {"path", "width", "height", "camera"});

    auto video = root.emplace<Capture::Video>("", scene, root.exports());
    video.param("width", &Capture::Video::width).range(int64_t{2}, MaxDimension).unit("px");
    video.param("height", &Capture::Video::height).range(int64_t{2}, MaxDimension).unit("px");
    video.param("fps", &Capture::Video::fps).range(1.0, 240.0).unit("fps");
    video.param("format", &Capture::Video::format).choices({"mp4", "mkv", "webm", "mov", "gif"});
    video.param("codec", &Capture::Video::codec);
    video.param("crf", &Capture::Video::crf).range(int64_t{0}, int64_t{51});
    video.param("preset", &Capture::Video::preset);
    video.param("camera", &Capture::Video::camera);
    video.param("dir", &Capture::Video::dir);
    video.param("mode", &Capture::Video::mode).choices({"realtime", "manual"});
    video.param("sync", &Capture::Video::sync).choices({"off", "viewport"});
    video.param("viewport", &Capture::Video::viewport);
    const Lattice::ExportId clockId = video.param("clock", &Capture::Video::clock, &Capture::Video::setClock);
    video.param("interval", &Capture::Video::interval).range(0.0, 1e12);
    video.param("recording", &Capture::Video::recording).locked().watch(video->recordingRev);
    video.param("frames", &Capture::Video::frames).unit("frame").locked().watch(video->framesRev);
    video.param("dropped", &Capture::Video::dropped).unit("frame").locked().watch(video->droppedRev);
    video.param("elapsed_s", &Capture::Video::elapsed_s).unit("s").locked().watch(video->elapsedRev);
    video->bindClock(clockId);
    video.action<std::optional<std::string>, std::optional<int64_t>, std::optional<int64_t>, std::optional<double>>(
        "start",
        [](Capture::Video& self, Lattice::ActionContext& context, std::optional<std::string> path,
           std::optional<int64_t> width, std::optional<int64_t> height, std::optional<double> fps) {
            context.emit(Lattice::Value{self.start(std::move(path), width, height, fps)});
        },
        {"path", "width", "height", "fps"});
    video.action("frame", [](Capture::Video& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.captureSingleFrame()});
    });
    video.action("stop", [](Capture::Video& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.stop()});
    });
    video.onMaintain(&Capture::Video::maintain);
    video.onRetire(&Capture::Video::retire);
}

extern "C" void configure(NodeConfigure root) {
    auto images = root.children<Capture::Image>();
    auto videos = root.children<Capture::Video>();
    const Scene* targetScene = !videos.empty()   ? &videos.front()->scene()
                               : !images.empty() ? &images.front()->scene()
                                                 : nullptr;
    if (!targetScene) return;

    std::vector<CameraEntry> cameras;
    for (const auto& entry : root.candidateNodes<Camera>()) {
        cameras.push_back({.name = std::string(entry.node.name()), .camera = entry.object});
    }

    std::vector<ViewportEntry> viewports;
    for (const auto& entry : root.candidateNodes<Viewport>()) {
        if (&entry.object->scene() != targetScene) continue;
        std::string path = entry.node.path();
        viewports.push_back({.path = path,
                             .name = std::string(entry.node.name()),
                             .parentName = parentSegment(path),
                             .viewport = entry.object});
    }

    for (auto* image : images) image->setTargets(cameras, viewports);
    for (auto* video : videos) video->setTargets(cameras, viewports);
}
