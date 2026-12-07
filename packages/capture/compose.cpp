#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <capture/ImageWriter.hpp>
#include <capture/VideoRecorder.hpp>
#include <graphics/FrameCapture.hpp>
#include <graphics/Scene.hpp>
#include <graphics/Viewport.hpp>
#include <graphics/objects/Camera.hpp>
#include <lattice-logger/Logger.hpp>

namespace {

constexpr int64_t DefaultWidth = 1920;
constexpr int64_t DefaultHeight = 1080;
constexpr int64_t MaxDimension = 16384;

std::string joinNames(const std::vector<std::string>& names) {
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out += ", ";
        out += names[i];
    }
    return out;
}

std::string timestampSuffix() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t raw = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &raw);
#else
    localtime_r(&raw, &tm);
#endif
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm) == 0) return "capture";
    return buf;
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

Scene* resolveActiveScene(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode) {
    const auto* node = runtime.registry.get(sceneNode);
    if (!node || node->state != Lattice::NodeState::Active) return nullptr;
    return static_cast<Scene*>(runtime.factory.resolve(sceneNode, runtime.blueprints.id<Scene>()));
}

Camera& resolveSceneCamera(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode, const std::string& requestedName) {
    const auto cameraType = runtime.blueprints.id<Camera>();
    std::vector<std::pair<std::string, Camera*>> cameras;
    std::vector<std::string> names;
    for (const auto childId : runtime.registry.children(sceneNode)) {
        const auto& child = runtime.registry.require(childId);
        if (child.state != Lattice::NodeState::Active || child.type() != cameraType) continue;
        auto* camera = static_cast<Camera*>(runtime.factory.resolve(childId, cameraType));
        if (!camera) continue;
        cameras.emplace_back(child.name, camera);
        names.push_back(child.name);
    }

    if (cameras.empty()) throw std::runtime_error("Scene has no cameras");

    if (!requestedName.empty()) {
        for (const auto& [name, camera] : cameras)
            if (name == requestedName) return *camera;
        throw std::invalid_argument(std::format("Unknown camera '{}'; available: {}", requestedName, joinNames(names)));
    }

    if (cameras.size() == 1) return *cameras.front().second;

    const auto viewportType = runtime.blueprints.id<Viewport>();
    std::vector<Camera*> viewportCameras;
    for (const auto childId : runtime.registry.children(sceneNode)) {
        const auto& child = runtime.registry.require(childId);
        if (child.state != Lattice::NodeState::Active || child.type() != viewportType) continue;
        auto* viewport = static_cast<Viewport*>(runtime.factory.resolve(childId, viewportType));
        if (viewport && viewport->camera() &&
            std::ranges::find(viewportCameras, viewport->camera()) == viewportCameras.end())
            viewportCameras.push_back(viewport->camera());
    }
    if (viewportCameras.size() == 1) return *viewportCameras.front();

    throw std::invalid_argument(std::format("Multiple cameras in scene ({}); specify camera name", joinNames(names)));
}

Lattice::NodeId resolveSceneViewportNode(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode,
                                         const std::string& requestedName) {
    const auto viewportType = runtime.blueprints.id<Viewport>();
    std::vector<std::pair<std::string, Lattice::NodeId>> viewports;
    std::vector<std::string> names;
    for (const auto childId : runtime.registry.children(sceneNode)) {
        const auto& child = runtime.registry.require(childId);
        if (child.state != Lattice::NodeState::Active || child.type() != viewportType) continue;
        viewports.emplace_back(child.name, childId);
        names.push_back(child.name);
    }

    if (viewports.empty()) throw std::runtime_error("No active Viewport in scene to synchronize with");

    if (!requestedName.empty()) {
        for (const auto& [name, id] : viewports)
            if (name == requestedName) return id;
        throw std::invalid_argument(
            std::format("Unknown viewport '{}'; available: {}", requestedName, joinNames(names)));
    }

    if (viewports.size() == 1) return viewports.front().second;

    throw std::invalid_argument(
        std::format("Multiple viewports in scene ({}); specify viewport name", joinNames(names)));
}

} // namespace

namespace Capture {

class Image final {
public:
    Image(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode) : runtime_(runtime), sceneNode_(sceneNode) {}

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

        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) throw std::runtime_error("Target scene node is not active");

        const std::string effectiveCamera = (cameraOpt && !cameraOpt->empty()) ? *cameraOpt : camera;
        Camera& cam = resolveSceneCamera(runtime_, sceneNode_, effectiveCamera);

        const CapturedFrame frame = captureFrame(*scene, cam, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        Capture::writeImage(outputPath, frame.width, frame.height, frame.rgba, static_cast<int>(quality));

        const auto abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
        return std::format("Saved {}x{} to {}", frame.width, frame.height, std::string(abs.begin(), abs.end()));
    }

private:
    Lattice::NodeSystem& runtime_;
    Lattice::NodeId sceneNode_;
};

class Video final {
public:
    using Clock = std::chrono::steady_clock;

    Video(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode) : runtime_(runtime), sceneNode_(sceneNode) {}

    ~Video() { retire(); }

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

    bool recording = false;
    int64_t frames = 0;
    int64_t dropped = 0;
    double elapsed_s = 0.0;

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

        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) throw std::runtime_error("Target scene node is not active");

        auto capturer = std::make_unique<FrameCapturer>(*scene);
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
        sessionMode_ = mode;
        sessionSync_ = sync;
        sessionCamera_ = camera;
        framePeriod_ = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / rate));
        nextFrameTime_ = Clock::now();
        syncDropped_ = 0;
        copiedThisFrame_ = false;
        viewportNode_ = Lattice::InvalidNodeId;
        viewportGeneration_ = 0;

        if (sessionSync_ == "viewport") {
            const Lattice::NodeId vpNode = resolveSceneViewportNode(runtime_, sceneNode_, viewport);
            auto* vp = static_cast<Viewport*>(runtime_.factory.resolve(vpNode, runtime_.blueprints.id<Viewport>()));
            if (!vp) throw std::runtime_error("Target viewport object is unavailable");
            viewportNode_ = vpNode;
            viewportGeneration_ = runtime_.registry.generation(vpNode);

            auto tap = std::make_shared<ViewportCapture>();
            tap->size = glm::uvec2{sessionWidth_, sessionHeight_};
            tap->onFrame = [this](Wgpu::CommandList& commands, Wgpu::Texture& texture) {
                onViewportFrame(commands, texture);
            };
            tap->onSubmitted = [this] { onViewportSubmitted(); };
            vp->setCapture(tap);
            tap_ = std::move(tap);
        }

        capturer_ = std::move(capturer);
        recorder_ = std::move(recorder);
        recording = true;
        frames = 0;
        dropped = 0;
        elapsed_s = 0.0;

        const auto abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
        return std::format("Recording {}x{} @ {:.3g} fps to {} (mode={}, sync={})", sessionWidth_, sessionHeight_, rate,
                           std::string(abs.begin(), abs.end()), sessionMode_, sessionSync_);
    }

    std::string captureSingleFrame() {
        if (!recording || !capturer_ || !recorder_) throw std::runtime_error("Video recording is not active");

        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) throw std::runtime_error("Target scene node is not active");
        Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);

        flushReadyFrames(true);
        if (!capturer_->submit(*scene, cam, sessionWidth_, sessionHeight_)) {
            for (auto& frame : capturer_->drain()) enqueueFrame(std::move(frame), true);
            if (!capturer_->submit(*scene, cam, sessionWidth_, sessionHeight_))
                throw std::runtime_error("GPU capturer staging buffers remained busy");
        }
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
            Logger::warning("Capture", "Video recording stopped after ffmpeg error: {}", err);
            return;
        }

        if (sessionSync_ == "viewport") {
            const auto* vpNode = runtime_.registry.get(viewportNode_);
            if (!vpNode || vpNode->state != Lattice::NodeState::Active ||
                runtime_.registry.generation(viewportNode_) != viewportGeneration_) {
                (void)finalize(false);
                Logger::warning("Capture", "Video recording stopped because synced viewport was removed");
            }
            return;
        }

        if (sessionMode_ == "realtime") {
            const auto now = Clock::now();
            if (now + std::chrono::microseconds(500) < nextFrameTime_) return;

            Scene* scene = resolveActiveScene(runtime_, sceneNode_);
            if (!scene) {
                (void)finalize(false);
                return;
            }
            try {
                Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);
                if (capturer_->submit(*scene, cam, sessionWidth_, sessionHeight_)) {
                    advanceSchedule(now);
                } else {
                    ++syncDropped_;
                    advanceSchedule(now);
                    updateCounters();
                }
            } catch (const std::exception& error) {
                (void)finalize(false);
                Logger::warning("Capture", "Video recording stopped: {}", error.what());
            }
        }
    }

    void retire() {
        if (!recording) return;
        try {
            (void)finalize(false);
        } catch (...) {}
    }

private:
    void onViewportFrame(Wgpu::CommandList& commands, Wgpu::Texture& texture) {
        copiedThisFrame_ = false;
        if (!recording || !capturer_ || !recorder_) return;
        if (texture.width() != sessionWidth_ || texture.height() != sessionHeight_) return;
        const auto now = Clock::now();
        if (now + std::chrono::microseconds(500) < nextFrameTime_) return;
        copiedThisFrame_ = capturer_->copyFrom(commands, texture);
        if (!copiedThisFrame_) ++syncDropped_;
        advanceSchedule(now);
    }

    void onViewportSubmitted() {
        if (!copiedThisFrame_ || !capturer_) return;
        capturer_->beginReadback();
        copiedThisFrame_ = false;
    }

    void advanceSchedule(Clock::time_point now) {
        nextFrameTime_ += framePeriod_;
        if (nextFrameTime_ + framePeriod_ * 3 < now) nextFrameTime_ = now + framePeriod_;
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

    void updateCounters() {
        if (!recorder_) return;
        frames = static_cast<int64_t>(recorder_->writtenFrames());
        dropped = static_cast<int64_t>(recorder_->droppedFrames() + syncDropped_);
        elapsed_s = recorder_->elapsedSeconds();
    }

    Capture::VideoSummary finalize(bool throwOnError) {
        tap_.reset();
        copiedThisFrame_ = false;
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
        recorder_.reset();
        capturer_.reset();
        return summary;
    }

    Lattice::NodeSystem& runtime_;
    Lattice::NodeId sceneNode_;

    std::unique_ptr<FrameCapturer> capturer_;
    std::unique_ptr<Capture::VideoRecorder> recorder_;
    std::shared_ptr<ViewportCapture> tap_;

    uint32_t sessionWidth_ = DefaultWidth;
    uint32_t sessionHeight_ = DefaultHeight;
    std::string sessionMode_;
    std::string sessionSync_;
    std::string sessionCamera_;
    Clock::duration framePeriod_{};
    Clock::time_point nextFrameTime_{};
    uint64_t syncDropped_ = 0;
    bool copiedThisFrame_ = false;
    Lattice::NodeId viewportNode_ = Lattice::InvalidNodeId;
    uint64_t viewportGeneration_ = 0;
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
    auto scene = root.mount<Scene>().ref();
    auto* runtime = scene.runtime();
    const Lattice::NodeId sceneNode = scene.id();

    auto image = root.emplace<Capture::Image>("", *runtime, sceneNode);
    image.param("width", &Capture::Image::width).range(int64_t{1}, MaxDimension);
    image.param("height", &Capture::Image::height).range(int64_t{1}, MaxDimension);
    image.param("format", &Capture::Image::format).choices({"png", "jpg", "bmp", "tga"});
    image.param("quality", &Capture::Image::quality).range(int64_t{1}, int64_t{100});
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

    auto video = root.emplace<Capture::Video>("", *runtime, sceneNode);
    video.param("width", &Capture::Video::width).range(int64_t{2}, MaxDimension);
    video.param("height", &Capture::Video::height).range(int64_t{2}, MaxDimension);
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
    video.param("recording", &Capture::Video::recording).locked();
    video.param("frames", &Capture::Video::frames).locked();
    video.param("dropped", &Capture::Video::dropped).locked();
    video.param("elapsed_s", &Capture::Video::elapsed_s).unit("s").locked();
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
