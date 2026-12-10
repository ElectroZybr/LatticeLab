#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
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
#include <Lattice/kernel/PipelineAPI.hpp>
#include <Lattice/kernel/ServiceAPI.hpp>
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

    Scene* scene = resolveActiveScene(runtime, sceneNode);
    const auto viewportType = runtime.blueprints.id<Viewport>();
    std::vector<Camera*> viewportCameras;
    for (const auto vpId : runtime.query.collect(runtime.ops.root(sceneNode), viewportType)) {
        const auto& vpNode = runtime.registry.require(vpId);
        if (vpNode.state != Lattice::NodeState::Active) continue;
        auto* viewport = static_cast<Viewport*>(runtime.factory.resolve(vpId, viewportType));
        if (!viewport || (scene && &viewport->scene() != scene)) continue;
        if (viewport->camera() && std::ranges::find(viewportCameras, viewport->camera()) == viewportCameras.end())
            viewportCameras.push_back(viewport->camera());
    }
    if (viewportCameras.size() == 1) return *viewportCameras.front();

    throw std::invalid_argument(std::format("Multiple cameras in scene ({}); specify camera name", joinNames(names)));
}

Lattice::NodeId resolveSceneViewportNode(Lattice::NodeSystem& runtime, Lattice::NodeId sceneNode,
                                         const std::string& requestedName) {
    Scene* scene = resolveActiveScene(runtime, sceneNode);
    if (!scene) throw std::runtime_error("Scene is unavailable");
    const auto viewportType = runtime.blueprints.id<Viewport>();
    std::vector<std::pair<std::string, Lattice::NodeId>> viewports;
    std::vector<std::string> names;
    for (const auto vpId : runtime.query.collect(runtime.ops.root(sceneNode), viewportType)) {
        const auto& vpNode = runtime.registry.require(vpId);
        if (vpNode.state != Lattice::NodeState::Active) continue;
        auto* viewport = static_cast<Viewport*>(runtime.factory.resolve(vpId, viewportType));
        if (!viewport || &viewport->scene() != scene) continue;
        std::string label = runtime.ops.stringPath(vpId);
        viewports.emplace_back(label, vpId);
        names.push_back(std::move(label));
    }

    if (viewports.empty()) throw std::runtime_error("No active Viewport in scene to synchronize with");

    if (!requestedName.empty()) {
        std::vector<std::pair<std::string, Lattice::NodeId>> shortMatches;
        for (const auto& [name, id] : viewports) {
            if (name == requestedName) return id;
            const auto& node = runtime.registry.require(id);
            const auto& parent = runtime.registry.require(node.parent);
            if (node.name == requestedName || parent.name == requestedName) shortMatches.emplace_back(name, id);
        }
        if (shortMatches.size() == 1) return shortMatches.front().second;
        if (shortMatches.size() > 1) {
            std::vector<std::string> ambiguous;
            for (const auto& [name, _] : shortMatches) ambiguous.push_back(name);
            throw std::invalid_argument(
                std::format("Ambiguous viewport '{}': {}", requestedName, joinNames(ambiguous)));
        }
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

struct StrictGate {
    std::atomic<bool> active{false};
    std::atomic<double> nextThreshold{0.0};
    std::mutex mutex;
    std::condition_variable cv;
    bool pendingCapture = false;
    double capturedClock = 0.0;

    Lattice::ResolvedExport sourceExport;
    int8_t sourceComponent = -1;
    const ServiceAPI* service = nullptr;

    std::optional<double> readSource() const {
        if (!sourceExport.get) return std::nullopt;
        const Lattice::Value raw = sourceExport.get(sourceExport.object);
        const auto coerced = Lattice::Exports::coerceLinkValue(raw, sourceComponent, Lattice::Value{0.0});
        if (!coerced) return std::nullopt;
        const double value = coerced->get<double>();
        return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    }

    void onStep() {
        if (!active.load(std::memory_order_acquire)) return;
        const auto cur = readSource();
        if (!cur) return;
        if (*cur + 1e-12 < nextThreshold.load(std::memory_order_acquire)) return;

        std::unique_lock lock(mutex);
        if (!active.load(std::memory_order_acquire)) return;
        pendingCapture = true;
        capturedClock = *cur;
        while (pendingCapture && active.load(std::memory_order_acquire) && !(service && service->retiring()))
            cv.wait_for(lock, std::chrono::milliseconds(10));
    }

    void release() {
        {
            std::lock_guard lock(mutex);
            active.store(false, std::memory_order_release);
            pendingCapture = false;
        }
        cv.notify_all();
    }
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
        if (recording && sessionMode_ == "realtime" && clockLinked_ && !gate_ && !capturingHostStep_) {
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

        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) throw std::runtime_error("Target scene node is not active");

        const ClockSourceInfo clockInfo = resolveClockSource();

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
        sessionFps_ = rate;
        sessionMode_ = mode;
        sessionSync_ = sync;
        sessionCamera_ = camera;
        clockLinked_ = (sessionMode_ == "realtime" && clockInfo.linked);
        nextFrameTime_ = Clock::now();
        syncDropped_ = 0;
        copiedThisFrame_ = false;
        viewportCaptureDue_ = false;
        pendingViewportClock_ = 0.0;
        viewportGatePending_ = false;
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

        if (clockLinked_) {
            std::shared_ptr<StrictGate> gate;
            if (clockInfo.pipeline) {
                gate = std::make_shared<StrictGate>();
                gate->sourceExport = clockInfo.resolved;
                gate->sourceComponent = clockInfo.component;
                gate->service = clockInfo.service;
                pipelineNode_ = clockInfo.pipelineNode;
                pipelineGeneration_ = clockInfo.pipelineGeneration;
                gateToken_ = clockInfo.pipeline->addAfterRun([gate] { gate->onStep(); });
                gate_ = gate;
                observedClockExports_ = clockInfo.chainExports;
                paramObserver_ =
                    runtime_.exports.observeParameters([this](Lattice::ExportId id, Lattice::ParamChange ch) {
                        if (ch != Lattice::ParamChange::Remove || !gate_) return;
                        if (std::ranges::find(observedClockExports_, id) != observedClockExports_.end())
                            gate_->release();
                    });
            }

            const double startClock = gate_ ? gate_->readSource().value_or(clock) : clock;
            nextClock_ = startClock;
            if (sessionSync_ == "off") {
                try {
                    Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);
                    captureStrictFrame(*scene, cam);
                    advanceClockThreshold(startClock);
                } catch (...) {
                    (void)finalize(false);
                    throw;
                }
            } else {
                viewportCaptureDue_ = true;
                pendingViewportClock_ = startClock;
                advanceClockThreshold(startClock);
            }
            if (gate_) {
                gate_->nextThreshold.store(nextClock_, std::memory_order_release);
                gate_->active.store(true, std::memory_order_release);
            }
        }

        updateCounters(true);

        const auto abs = std::filesystem::absolute(outputPath).lexically_normal().u8string();
        return std::format("Recording {}x{} @ {:.3g} fps to {} (mode={}, sync={}{})", sessionWidth_, sessionHeight_,
                           rate, std::string(abs.begin(), abs.end()), sessionMode_, sessionSync_,
                           clockLinked_ ? (gate_ ? ", clock=strict" : ", clock=host") : "");
    }

    std::string captureSingleFrame() {
        if (!recording || !capturer_ || !recorder_) throw std::runtime_error("Video recording is not active");

        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) throw std::runtime_error("Target scene node is not active");
        Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);

        captureStrictFrame(*scene, cam);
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

        if (gate_) {
            const auto* pipeNode = runtime_.registry.get(pipelineNode_);
            if (!pipeNode || pipeNode->state != Lattice::NodeState::Active ||
                runtime_.registry.generation(pipelineNode_) != pipelineGeneration_) {
                (void)finalize(false);
                Lattice::Message::warning("Capture", "Video recording stopped because clock pipeline was removed");
                return;
            }
        }

        if (sessionSync_ == "viewport") {
            const auto* vpNode = runtime_.registry.get(viewportNode_);
            if (!vpNode || vpNode->state != Lattice::NodeState::Active ||
                runtime_.registry.generation(viewportNode_) != viewportGeneration_) {
                (void)finalize(false);
                Lattice::Message::warning("Capture", "Video recording stopped because synced viewport was removed");
            }
            return;
        }

        if (sessionMode_ != "realtime") return;

        if (gate_) {
            bool hasPending = false;
            double capturedClock = 0.0;
            {
                std::lock_guard lock(gate_->mutex);
                if (gate_->pendingCapture) {
                    hasPending = true;
                    capturedClock = gate_->capturedClock;
                }
            }
            if (!hasPending) return;

            Scene* scene = resolveActiveScene(runtime_, sceneNode_);
            if (!scene) {
                (void)finalize(false);
                return;
            }
            try {
                Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);
                captureStrictFrame(*scene, cam);
                advanceClockThreshold(capturedClock);
                {
                    std::lock_guard lock(gate_->mutex);
                    gate_->pendingCapture = false;
                }
                gate_->cv.notify_all();
                updateCounters();
            } catch (const std::exception& error) {
                (void)finalize(false);
                Lattice::Message::warning("Capture", "Video recording stopped: {}", error.what());
            }
            return;
        }

        if (clockLinked_) return;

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
    struct ClockSourceInfo {
        bool linked = false;
        Lattice::ExportId sourceId = Lattice::InvalidExportId;
        Lattice::NodeId sourceOwner = Lattice::InvalidNodeId;
        int8_t component = -1;
        Lattice::ResolvedExport resolved;
        std::vector<Lattice::ExportId> chainExports;
        Lattice::NodeId pipelineNode = Lattice::InvalidNodeId;
        uint64_t pipelineGeneration = 0;
        Lattice::Pipeline* pipeline = nullptr;
        const ServiceAPI* service = nullptr;
    };

    ClockSourceInfo resolveClockSource() const {
        ClockSourceInfo info;
        if (clockId_ == Lattice::InvalidExportId) return info;

        Lattice::ExportId cur = clockId_;
        while (const auto* lnk = runtime_.exports.link(cur)) {
            info.linked = true;
            if (lnk->target == Lattice::InvalidExportId) {
                throw std::runtime_error(std::format("Clock link '{}' is broken", lnk->name));
            }
            const auto* targetEntry = runtime_.exports.get(lnk->target);
            const auto* targetNode = targetEntry ? runtime_.registry.get(targetEntry->owner) : nullptr;
            if (!targetNode || targetNode->state != Lattice::NodeState::Active) {
                throw std::runtime_error(std::format("Clock target '{}' is not active", lnk->name));
            }
            if (lnk->component >= 0) info.component = lnk->component;
            info.chainExports.push_back(lnk->target);
            info.sourceId = lnk->target;
            info.sourceOwner = targetEntry->owner;
            cur = lnk->target;
        }
        if (!info.linked) return info;

        info.resolved = runtime_.exports.resolve(info.sourceId);
        info.service = runtime_.ops.service(info.sourceOwner);

        const auto pipelineType = runtime_.blueprints.id<Lattice::Pipeline>();
        if (auto* direct = static_cast<Lattice::Pipeline*>(runtime_.factory.resolve(info.sourceOwner, pipelineType))) {
            info.pipeline = direct;
            info.pipelineNode = info.sourceOwner;
            info.pipelineGeneration = runtime_.registry.generation(info.sourceOwner);
            return info;
        }

        for (const Lattice::NodeId childId : runtime_.registry.children(info.sourceOwner)) {
            const auto* child = runtime_.registry.get(childId);
            if (!child || child->state != Lattice::NodeState::Active || child->type() != pipelineType) continue;
            auto* candidate = static_cast<Lattice::Pipeline*>(runtime_.factory.resolve(childId, pipelineType));
            if (!candidate) continue;
            if (!info.pipeline || child->name == "step") {
                info.pipeline = candidate;
                info.pipelineNode = childId;
                info.pipelineGeneration = runtime_.registry.generation(childId);
                if (child->name == "step") break;
            }
        }
        return info;
    }

    double effectiveInterval() const noexcept {
        if (interval > 0.0 && std::isfinite(interval)) return std::max(interval, 1e-9);
        return clockLinked_ ? 1.0 : (1.0 / sessionFps_);
    }

    void advanceClockThreshold(double captured) {
        const double step = effectiveInterval();
        nextClock_ += step;
        if (nextClock_ <= captured + 1e-12) nextClock_ = captured + step;
        if (gate_) gate_->nextThreshold.store(nextClock_, std::memory_order_release);
    }

    void captureStrictFrame(Scene& scene, Camera& cam) {
        flushReadyFrames(true);
        if (!capturer_->submit(scene, cam, sessionWidth_, sessionHeight_)) {
            for (auto& frame : capturer_->drain()) enqueueFrame(std::move(frame), true);
            if (!capturer_->submit(scene, cam, sessionWidth_, sessionHeight_)) {
                throw std::runtime_error("GPU capturer staging buffers remained busy");
            }
        }
    }

    void captureHostClockStep(double value) {
        Scene* scene = resolveActiveScene(runtime_, sceneNode_);
        if (!scene) return;
        capturingHostStep_ = true;
        struct Reset {
            bool& flag;
            ~Reset() { flag = false; }
        } reset{capturingHostStep_};
        try {
            Camera& cam = resolveSceneCamera(runtime_, sceneNode_, sessionCamera_);
            captureStrictFrame(*scene, cam);
            advanceClockThreshold(value);
            updateCounters();
        } catch (const std::exception& error) {
            (void)finalize(false);
            Lattice::Message::warning("Capture", "Video recording stopped: {}", error.what());
        }
    }

    void onViewportFrame(Wgpu::CommandList& commands, Wgpu::Texture& texture) {
        copiedThisFrame_ = false;
        viewportGatePending_ = false;
        if (!recording || !capturer_ || !recorder_) return;
        if (texture.width() != sessionWidth_ || texture.height() != sessionHeight_) return;

        if (clockLinked_) {
            bool captureGate = false;
            double capturedClock = 0.0;
            if (gate_) {
                std::lock_guard lock(gate_->mutex);
                if (gate_->pendingCapture) {
                    captureGate = true;
                    capturedClock = gate_->capturedClock;
                }
            }
            if (!captureGate && !viewportCaptureDue_) return;
            if (!captureGate) capturedClock = pendingViewportClock_;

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
                if (captureGate) advanceClockThreshold(capturedClock);
                viewportCaptureDue_ = false;
            }
            viewportGatePending_ = captureGate;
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
        if (viewportGatePending_ && gate_) {
            {
                std::lock_guard lock(gate_->mutex);
                gate_->pendingCapture = false;
            }
            gate_->cv.notify_all();
            viewportGatePending_ = false;
        }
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
        if (paramObserver_ != 0) {
            runtime_.exports.unobserveParameters(paramObserver_);
            paramObserver_ = 0;
        }
        observedClockExports_.clear();
        if (gate_) {
            gate_->release();
            if (gateToken_ != 0) {
                const auto* pipeNode = runtime_.registry.get(pipelineNode_);
                if (pipeNode && pipeNode->state == Lattice::NodeState::Active &&
                    runtime_.registry.generation(pipelineNode_) == pipelineGeneration_) {
                    if (auto* pipe = static_cast<Lattice::Pipeline*>(
                            runtime_.factory.resolve(pipelineNode_, runtime_.blueprints.id<Lattice::Pipeline>()))) {
                        pipe->removeAfterRun(gateToken_);
                    }
                }
                gateToken_ = 0;
            }
            gate_.reset();
        }
        pipelineNode_ = Lattice::InvalidNodeId;
        pipelineGeneration_ = 0;
        tap_.reset();
        copiedThisFrame_ = false;
        viewportCaptureDue_ = false;
        viewportGatePending_ = false;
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

    Lattice::NodeSystem& runtime_;
    Lattice::NodeId sceneNode_;

    std::unique_ptr<FrameCapturer> capturer_;
    std::unique_ptr<Capture::VideoRecorder> recorder_;
    std::shared_ptr<ViewportCapture> tap_;
    std::shared_ptr<StrictGate> gate_;
    uint64_t gateToken_ = 0;
    uint64_t paramObserver_ = 0;
    std::vector<Lattice::ExportId> observedClockExports_;
    Lattice::NodeId pipelineNode_ = Lattice::InvalidNodeId;
    uint64_t pipelineGeneration_ = 0;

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
    bool viewportGatePending_ = false;
    double pendingViewportClock_ = 0.0;
    double nextClock_ = 0.0;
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
    auto scene = root.mount<Scene>();
    auto* runtime = scene.runtime();
    const Lattice::NodeId sceneNode = scene.id();

    auto image = root.emplace<Capture::Image>("", *runtime, sceneNode);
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

    auto video = root.emplace<Capture::Video>("", *runtime, sceneNode);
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
