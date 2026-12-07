#include <lattice-test/Tests.hpp>

#include <capture/ImageWriter.hpp>
#include <capture/VideoRecorder.hpp>
#include <graphics/FrameCapture.hpp>
#include <graphics/Scene.hpp>
#include <graphics/objects/Camera.hpp>
#include <wgpu/Device.hpp>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

struct TempDir {
    std::filesystem::path root;

    explicit TempDir(const std::string& label)
        : root(std::filesystem::temp_directory_path() /
               ("capture-test-" + label + "-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::create_directories(root);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good(), "output file opened for reading");
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

uint32_t readU32BE(const std::vector<uint8_t>& bytes, size_t offset) {
    return (uint32_t(bytes[offset]) << 24) | (uint32_t(bytes[offset + 1]) << 16) | (uint32_t(bytes[offset + 2]) << 8) |
           uint32_t(bytes[offset + 3]);
}

uint32_t readU32LE(const std::vector<uint8_t>& bytes, size_t offset) {
    return uint32_t(bytes[offset]) | (uint32_t(bytes[offset + 1]) << 8) | (uint32_t(bytes[offset + 2]) << 16) |
           (uint32_t(bytes[offset + 3]) << 24);
}

uint16_t readU16LE(const std::vector<uint8_t>& bytes, size_t offset) {
    return uint16_t(bytes[offset]) | (uint16_t(bytes[offset + 1]) << 8);
}

bool hasArg(const std::vector<std::string>& args, std::string_view value) {
    return std::ranges::find(args, value) != args.end();
}

bool hasArgPair(const std::vector<std::string>& args, std::string_view key, std::string_view val) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == key && args[i + 1] == val) return true;
    return false;
}

TEST(Capture_writeImageSupportsFormatsAndValidation, Lattice::Fixture) {
    TempDir dir("formats");
    constexpr uint32_t W = 4;
    constexpr uint32_t H = 3;
    std::vector<uint8_t> rgba(size_t(W) * H * 4, 255);
    rgba[0] = 255;
    rgba[1] = 0;
    rgba[2] = 0;

    // PNG in a nested directory that does not yet exist.
    const auto pngPath = dir.root / "nested" / "out.png";
    Capture::writeImage(pngPath, W, H, rgba);
    const auto png = readBytes(pngPath);
    REQUIRE(png.size() > 24 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G',
            "PNG file has valid signature");
    CHECK(readU32BE(png, 16) == W);
    CHECK(readU32BE(png, 20) == H);

    // Case-insensitive extension check.
    const auto upperPng = dir.root / "UPPER.PNG";
    Capture::writeImage(upperPng, W, H, rgba);
    CHECK(std::filesystem::is_regular_file(upperPng));

    // JPG & JPEG
    const auto jpgPath = dir.root / "out.jpg";
    Capture::writeImage(jpgPath, W, H, rgba);
    const auto jpg = readBytes(jpgPath);
    REQUIRE(jpg.size() > 3 && jpg[0] == 0xFF && jpg[1] == 0xD8 && jpg[2] == 0xFF, "JPG has SOI marker");

    const auto jpegPath = dir.root / "out.jpeg";
    Capture::writeImage(jpegPath, W, H, rgba);
    const auto jpeg = readBytes(jpegPath);
    REQUIRE(jpeg.size() > 3 && jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[2] == 0xFF, "JPEG has SOI marker");

    // BMP
    const auto bmpPath = dir.root / "out.bmp";
    Capture::writeImage(bmpPath, W, H, rgba);
    const auto bmp = readBytes(bmpPath);
    REQUIRE(bmp.size() > 26 && bmp[0] == 'B' && bmp[1] == 'M', "BMP has BM header");
    CHECK(readU32LE(bmp, 18) == W);
    CHECK(readU32LE(bmp, 22) == H);

    // TGA (stb writes either uncompressed true-color type 2 or RLE true-color type 10)
    const auto tgaPath = dir.root / "out.tga";
    Capture::writeImage(tgaPath, W, H, rgba);
    const auto tga = readBytes(tgaPath);
    REQUIRE(tga.size() > 18 && (tga[2] == 2 || tga[2] == 10), "TGA has true-color header");
    CHECK(readU16LE(tga, 12) == W);
    CHECK(readU16LE(tga, 14) == H);

    // Validation errors.
    for (const auto& bad : {dir.root / "bad.gif", dir.root / "noext"}) {
        bool threw = false;
        try {
            Capture::writeImage(bad, W, H, rgba);
        } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    }
    bool sizeThrew = false;
    try {
        Capture::writeImage(dir.root / "short.png", W, H, std::vector<uint8_t>(4, 0));
    } catch (const std::invalid_argument&) { sizeThrew = true; }
    CHECK(sizeThrew);

    bool zeroThrew = false;
    try {
        Capture::writeImage(dir.root / "zero.png", 0, H, {});
    } catch (const std::invalid_argument&) { zeroThrew = true; }
    CHECK(zeroThrew);
}

TEST(Capture_buildFfmpegArgsSelectsCodecsAndValidatesInputs, Lattice::Fixture) {
    const auto mp4Args = Capture::buildFfmpegArgs(
        {.path = "/tmp/clip.mp4", .width = 1280, .height = 720, .fps = 60.0, .pixelFormat = PixelFormat::BGRA8});
    CHECK(hasArgPair(mp4Args, "-pix_fmt", "bgra"));
    CHECK(hasArgPair(mp4Args, "-video_size", "1280x720"));
    CHECK(hasArgPair(mp4Args, "-c:v", "libx264"));
    CHECK(hasArgPair(mp4Args, "-movflags", "+faststart"));

    const auto webmArgs = Capture::buildFfmpegArgs(
        {.path = "/tmp/clip.webm", .width = 640, .height = 360, .fps = 30.0, .pixelFormat = PixelFormat::RGBA8});
    CHECK(hasArgPair(webmArgs, "-pix_fmt", "rgba"));
    CHECK(hasArgPair(webmArgs, "-c:v", "libvpx-vp9"));
    CHECK(hasArgPair(webmArgs, "-b:v", "0"));

    const auto gifArgs = Capture::buildFfmpegArgs({.path = "/tmp/clip.gif", .width = 121, .height = 99, .fps = 15.0});
    CHECK(hasArg(gifArgs, "split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse"));

    const auto nvencArgs = Capture::buildFfmpegArgs({.path = "/tmp/clip.mkv",
                                                     .width = 640,
                                                     .height = 480,
                                                     .fps = 60.0,
                                                     .codec = "h264_nvenc",
                                                     .crf = 20,
                                                     .preset = "p4"});
    CHECK(hasArgPair(nvencArgs, "-c:v", "h264_nvenc"));
    CHECK(hasArgPair(nvencArgs, "-preset", "p4"));
    CHECK(hasArgPair(nvencArgs, "-cq", "20"));

    // Odd dimensions rejected for yuv420p codecs.
    bool oddThrew = false;
    try {
        (void)Capture::buildFfmpegArgs({.path = "/tmp/bad.mp4", .width = 641, .height = 480, .fps = 30.0});
    } catch (const std::invalid_argument&) { oddThrew = true; }
    CHECK(oddThrew);

    // Unsupported extension rejected.
    bool extThrew = false;
    try {
        (void)Capture::buildFfmpegArgs({.path = "/tmp/bad.avi", .width = 640, .height = 480, .fps = 30.0});
    } catch (const std::invalid_argument&) { extThrew = true; }
    CHECK(extThrew);

    // Invalid CRF / FPS rejected.
    bool crfThrew = false;
    try {
        (void)Capture::buildFfmpegArgs({.path = "/tmp/bad.mp4", .width = 640, .height = 480, .fps = 30.0, .crf = 99});
    } catch (const std::invalid_argument&) { crfThrew = true; }
    CHECK(crfThrew);
}

TEST(Capture_videoRecorderStreamsSyntheticFramesToMp4, Lattice::Fixture) {
    if (!Capture::findFfmpegExecutable()) SKIP("ffmpeg not found in PATH");
    TempDir dir("video");
    const auto out = dir.root / "nested" / "synthetic.mp4";
    constexpr uint32_t W = 64;
    constexpr uint32_t H = 48;

    Capture::VideoRecorder recorder(
        {.path = out, .width = W, .height = H, .fps = 10.0, .pixelFormat = PixelFormat::BGRA8, .preset = "ultrafast"});
    for (int i = 0; i < 10; ++i) {
        std::vector<uint8_t> frame(size_t(W) * H * 4, 255);
        for (size_t p = 0; p < frame.size(); p += 4) {
            frame[p + 0] = static_cast<uint8_t>(i * 20);
            frame[p + 1] = 80;
            frame[p + 2] = 200;
            frame[p + 3] = 255;
        }
        REQUIRE(recorder.enqueue(std::move(frame), true), "enqueue frame succeeded");
    }
    const auto summary = recorder.stop();
    CHECK(summary.frames == 10u);
    CHECK(summary.dropped == 0u);
    const auto bytes = readBytes(out);
    REQUIRE(bytes.size() > 16, "MP4 output file is non-empty");
    CHECK(bytes[4] == 'f' && bytes[5] == 't' && bytes[6] == 'y' && bytes[7] == 'p');
}

TEST(Capture_sceneFrameAndVideoEndToEndWriteValidFiles, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    auto& device = *native;

    TempDir dir("scene");
    const auto pngOut = dir.root / "scene.png";
    const auto mp4Out = dir.root / "scene.mp4";
    {
        Scene scene{device};
        scene.background = Lattice::Rgb{0.1f, 0.2f, 0.8f};
        Camera camera;
        camera.setPosition({0.0f, 0.0f, 4.0f});
        const CapturedFrame frame = captureFrame(scene, camera, 32, 24);
        Capture::writeImage(pngOut, frame.width, frame.height, frame.rgba);

        if (Capture::findFfmpegExecutable()) {
            FrameCapturer capturer(scene);
            Capture::VideoRecorder recorder({.path = mp4Out,
                                             .width = 64,
                                             .height = 48,
                                             .fps = 24.0,
                                             .pixelFormat = capturer.pixelFormat(),
                                             .preset = "ultrafast"});
            for (int i = 0; i < 5; ++i) {
                if (!capturer.submit(scene, camera, 64, 48)) {
                    for (auto& ready : capturer.drain()) recorder.enqueue(std::move(ready.pixels), true);
                    REQUIRE(capturer.submit(scene, camera, 64, 48), "submitted frame after drain");
                }
            }
            for (auto& ready : capturer.drain()) recorder.enqueue(std::move(ready.pixels), true);
            const auto summary = recorder.stop();
            CHECK(summary.frames == 5u);
            CHECK(summary.dropped == 0u);
            CHECK(std::filesystem::is_regular_file(mp4Out));
        }
    }
    const auto png = readBytes(pngOut);
    REQUIRE(png.size() > 24 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
    CHECK(readU32BE(png, 16) == 32);
    CHECK(readU32BE(png, 20) == 24);
}

TEST(Capture_strictScaleRecordingWithWorkerPipeline, Lattice::Fixture) {
    if (!Capture::findFfmpegExecutable()) SKIP("ffmpeg not found in PATH");

    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> native;
    try {
        native = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }

    const std::filesystem::path project = LAB_ROOT;
    const std::filesystem::path searchRoot =
        std::filesystem::exists(project / "packages") ? (project / "packages") : project;
    std::filesystem::path captureLibPath;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(searchRoot)) {
        if (!entry.is_regular_file()) continue;
        const auto& p = entry.path();
        if (p.extension() == DynamicLibrary::extension() && (p.stem() == "libCapture" || p.stem() == "Capture")) {
            captureLibPath = p;
            break;
        }
    }
    REQUIRE(!captureLibPath.empty(), "built Capture shared library found");

    DLLoader libraries;
    auto* lib = libraries.loadLibrary(captureLibPath);
    REQUIRE(lib != nullptr, "Capture shared library loaded");
    auto composeFn = lib->symbol<void (*)(NodeBuild)>("compose");
    REQUIRE(composeFn != nullptr, "Capture exports compose");

    Lattice::Context runtime;
    const auto captureBp = runtime.blueprints.addComposition("Capture", composeFn);

    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(Lattice::InvalidNodeId, "root");
    auto sceneNode = NodeBuild{root, nodes}.emplaceShared<Scene>("main", *native);
    auto camNode = NodeBuild{sceneNode.id(), nodes}.emplace<Camera>("front");
    camNode->setPosition({0.0f, 0.0f, 4.0f});
    const auto captureNode = nodes.builder.add(root, captureBp, "Capture");
    struct Cleanup {
        Lattice::NodeOps& ops;
        Lattice::NodeId root;
        ~Cleanup() {
            if (ops.collectTree(root).size() >= 0) ops.destroyBranch(root);
        }
    } cleanup{nodes.ops, root};
    Lattice::NodeId videoNode = Lattice::InvalidNodeId;
    for (const auto childId : nodes.registry.children(captureNode)) {
        const auto& child = nodes.registry.require(childId);
        if (child.type() != Lattice::InvalidBlueprintId &&
            runtime.blueprints.require(child.type()).shortName() == "Video") {
            videoNode = childId;
            break;
        }
    }
    REQUIRE(videoNode != Lattice::InvalidNodeId, "Capture/Video node created");

    struct SimSource { std::atomic<int64_t> steps{0}; };
    auto simBranch = NodeBuild{root, nodes}.branch("sim");
    auto simObj = simBranch.emplace<SimSource>("src");
    auto stepPipe = simBranch.emplace<Lattice::Pipeline>("step");
    struct TickStage final : Lattice::PipelineAPI {
        SimSource& src;
        explicit TickStage(SimSource& s) : src(s) {}
        void run() override { src.steps.fetch_add(1, std::memory_order_release); }
    } tickStage{*simObj};
    stepPipe->setStages({&tickStage});

    const Lattice::ExportId simStepsId = nodes.exports.accessor<int64_t>(
        simBranch.id(), "steps", [s = simObj.operator->()] { return s->steps.load(std::memory_order_acquire); },
        [](const int64_t&) -> Lattice::ParamResult { return {}; });
    nodes.ops.maintain();

    const Lattice::ExportId widthId = nodes.exports.find(videoNode, "width");
    const Lattice::ExportId heightId = nodes.exports.find(videoNode, "height");
    const Lattice::ExportId fpsId = nodes.exports.find(videoNode, "fps");
    const Lattice::ExportId presetId = nodes.exports.find(videoNode, "preset");
    const Lattice::ExportId clockId = nodes.exports.find(videoNode, "clock");
    const Lattice::ExportId intervalId = nodes.exports.find(videoNode, "interval");
    const Lattice::ExportId framesId = nodes.exports.find(videoNode, "frames");
    const Lattice::ExportId droppedId = nodes.exports.find(videoNode, "dropped");

    REQUIRE(nodes.exports.set(widthId, Lattice::Value{int64_t{64}}));
    REQUIRE(nodes.exports.set(heightId, Lattice::Value{int64_t{48}}));
    REQUIRE(nodes.exports.set(fpsId, Lattice::Value{10.0}));
    REQUIRE(nodes.exports.set(presetId, Lattice::Value{"ultrafast"}));
    REQUIRE(nodes.exports.set(intervalId, Lattice::Value{5.0}));
    REQUIRE(nodes.exports.link(clockId, simStepsId, "/sim/steps"));

    TempDir dir("strict");
    const auto outMp4 = dir.root / "strict_steps.mp4";
    {
        Lattice::ActionContext ctx{videoNode};
        const Lattice::Value pathArg{outMp4.string()};
        nodes.exports.invoke(nodes.exports.find(videoNode, "start"), ctx, std::span{&pathArg, 1});
    }

    // Phase 1: run 15 steps on a worker thread with interval = 5 -> captures steps 0, 5, 10, 15 (4 frames).
    // Step 15 advances nextClock_ to 20 while blocking until maintain() captures step 15.
    std::atomic<bool> phase1Done{false};
    std::thread worker1([&] {
        for (int i = 0; i < 15; ++i) stepPipe->run();
        phase1Done.store(true, std::memory_order_release);
    });
    const auto deadline1 = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!phase1Done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline1) {
        nodes.ops.maintain();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    worker1.join();
    REQUIRE(phase1Done.load(), "phase 1 (15 steps) completed without deadlock");

    // Dynamically change interval from 5 to 10 before step 20 runs:
    // step 20 hits existing nextClock_=20 and advances threshold to 30, 40, 50 -> total 8 frames.
    REQUIRE(nodes.exports.set(intervalId, Lattice::Value{10.0}));

    std::atomic<bool> phase2Done{false};
    std::thread worker2([&] {
        for (int i = 0; i < 35; ++i) stepPipe->run();
        phase2Done.store(true, std::memory_order_release);
    });
    const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!phase2Done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline2) {
        nodes.ops.maintain();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    worker2.join();
    REQUIRE(phase2Done.load(), "phase 2 (35 steps) completed without deadlock");

    for (int i = 0; i < 5; ++i) nodes.ops.maintain();

    {
        Lattice::ActionContext ctx{videoNode};
        nodes.exports.invoke(nodes.exports.find(videoNode, "stop"), ctx);
    }

    CHECK(nodes.exports.value<int64_t>(framesId) == 8);
    CHECK(nodes.exports.value<int64_t>(droppedId) == 0);
    REQUIRE(std::filesystem::is_regular_file(outMp4));
    const auto mp4Bytes = readBytes(outMp4);
    REQUIRE(mp4Bytes.size() > 16);
    CHECK(mp4Bytes[4] == 'f' && mp4Bytes[5] == 't' && mp4Bytes[6] == 'y' && mp4Bytes[7] == 'p');
}

}
