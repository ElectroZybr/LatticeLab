#include <RmlUi/Core.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <lattice-test/Tests.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/Runtime.hpp>
#include <rgui/Stage.hpp>
#include <rgui/ThemeStyle.hpp>
#include <rgui/WgpuRenderer.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

namespace {

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(std::string_view name) {
        path = std::filesystem::current_path() / "build" / "test_tmp" / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void writeTextFile(const std::filesystem::path& p, std::string_view text) {
    std::ofstream out(p, std::ios::trunc);
    out << text;
}

void writeTgaFile(const std::filesystem::path& p, uint32_t w, uint32_t h, const uint8_t* rgba) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    uint8_t hdr[18]{};
    hdr[2] = 2;
    hdr[12] = uint8_t(w & 0xFF);
    hdr[13] = uint8_t((w >> 8) & 0xFF);
    hdr[14] = uint8_t(h & 0xFF);
    hdr[15] = uint8_t((h >> 8) & 0xFF);
    hdr[16] = 32;
    hdr[17] = 0x28;
    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    std::vector<uint8_t> row(w * 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* px = rgba + (size_t(y) * w + x) * 4;
            row[x * 4 + 0] = px[2];
            row[x * 4 + 1] = px[1];
            row[x * 4 + 2] = px[0];
            row[x * 4 + 3] = px[3];
        }
        out.write(reinterpret_cast<const char*>(row.data()), std::streamsize(row.size()));
    }
}

struct Readback {
    uint32_t width = 0, height = 0, bpr = 0;
    std::vector<std::byte> data;
    std::array<uint8_t, 4> at(uint32_t x, uint32_t y) const {
        const auto* p = reinterpret_cast<const uint8_t*>(data.data() + size_t(y) * bpr + size_t(x) * 4);
        return {p[0], p[1], p[2], p[3]};
    }
};

Readback renderAndReadback(Wgpu::Device& device, Rgui::WgpuRenderer& renderer, uint32_t w, uint32_t h,
                           std::string_view rml, std::array<float, 4> clearColor = {0, 0, 0, 1},
                           const Rml::SharedPtr<Rml::StyleSheetContainer>& extraCss = nullptr) {
    Wgpu::Texture target(
        device, Wgpu::TextureDesc{w, h, 1, 1, Wgpu::TextureFormat::RGBA8Unorm,
                                  Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource, "rgui/t"});
    Rml::Context* ctx = Rml::CreateContext("test", Rml::Vector2i(int(w), int(h)));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocumentFromMemory(std::string(rml));
    REQUIRE(doc != nullptr);
    if (extraCss) doc->SetStyleSheetContainer(extraCss);
    doc->Show();
    ctx->Update();
    renderer.renderFrame(target.view(), Wgpu::TextureFormat::RGBA8Unorm, w, h, *ctx, clearColor);

    const uint32_t bpr = ((w * 4 + 255) / 256) * 256;
    Wgpu::Buffer rb(device, Wgpu::BufferDesc{size_t(bpr) * h,
                                             Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource, "rb"});
    Wgpu::CommandList copy(device);
    WGPUTexelCopyTextureInfo src{.texture = target.native(), .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyBufferInfo dst{.layout = {.bytesPerRow = bpr, .rowsPerImage = h}, .buffer = rb.native()};
    WGPUExtent3D ext{w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(copy.encoder(), &src, &dst, &ext);
    copy.submit();

    Readback out{w, h, bpr, std::vector<std::byte>(size_t(bpr) * h)};
    device.readBuffer(rb, 0, out.data);
    doc->Close();
    Rml::RemoveContext("test");
    return out;
}

std::unique_ptr<Wgpu::Device> tryCreateDevice(Wgpu::Instance& instance) {
    try {
        return std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    return nullptr;
}

} // namespace

TEST(Renderer_LoadsRasterAndSvgTextures, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    TempDir tmp("rgui_f2");

    const std::array<uint8_t, 16> raw{200, 0, 0, 128, 200, 0, 0, 128, 200, 0, 0, 128, 200, 0, 0, 128};
    const auto tgaPath = tmp.path / "half_red.tga";
    writeTgaFile(tgaPath, 2, 2, raw.data());

    const auto maskSvg = tmp.path / "box.svg";
    writeTextFile(maskSvg,
                  "<svg width='24' height='24' viewBox='0 0 24 24'><rect width='24' height='24' fill='#000'/></svg>");
    const auto colorSvg = tmp.path / "blue.color.svg";
    writeTextFile(
        colorSvg,
        "<svg width='24' height='24' viewBox='0 0 24 24'><rect width='24' height='24' fill='#0080ff'/></svg>");

    {
        Rgui::WgpuRenderer renderer(*dev);
        Rgui::RmlSession session(&renderer);
        renderer.setIconResolver([&](std::string_view name) -> std::optional<std::string> {
            if (name == "badge") return "<svg width='24' height='24'><rect width='24' height='24' fill='#fff'/></svg>";
            return std::nullopt;
        });

        Rml::Vector2i d{};
        const auto hTga = renderer.LoadTexture(d, tgaPath.string());
        CHECK(hTga != 0);
        CHECK(d.x == 2);
        CHECK(d.y == 2);

        renderer.setDpiScale(1.0f);
        const auto hSvg1 = renderer.LoadTexture(d, maskSvg.string());
        CHECK(hSvg1 != 0);
        CHECK(d.x == 24);
        renderer.setDpiScale(2.0f);
        const auto hSvg2 = renderer.LoadTexture(d, maskSvg.string());
        CHECK(hSvg2 != 0);
        CHECK(d.x == 48);
        CHECK(d.y == 48);
        renderer.setDpiScale(1.0f);

        const auto hColor = renderer.LoadTexture(d, colorSvg.string());
        const auto hInline =
            renderer.LoadTexture(d, "svg:<svg width='16' height='16'><rect width='16' height='16' fill='#000'/></svg>");
        const auto hIcon = renderer.LoadTexture(d, "icon://badge");
        CHECK(hColor != 0);
        CHECK(hInline != 0);
        CHECK(hIcon != 0);
        CHECK(renderer.LoadTexture(d, "icon://missing") == 0);

        renderer.ReleaseTexture(hTga);
        renderer.ReleaseTexture(hSvg1);
        renderer.ReleaseTexture(hSvg2);
        renderer.ReleaseTexture(hColor);
        renderer.ReleaseTexture(hInline);
        renderer.ReleaseTexture(hIcon);

        const std::string rml = "<rml><head><style>body{margin:0;background:#000;}"
                                "img{display:block;position:absolute;width:24px;height:24px;}</style></head><body>"
                                "<img src='" +
                                maskSvg.string() +
                                "' style='left:0px;top:0px;image-color:#ff0000;'/>"
                                "<img src='" +
                                colorSvg.string() +
                                "' style='left:30px;top:0px;'/>"
                                "<img src='" +
                                tgaPath.string() +
                                "' style='left:60px;top:0px;'/>"
                                "</body></rml>";
        const auto rb = renderAndReadback(*dev, renderer, 96, 32, rml, {0, 0, 0, 1});
        const auto pMask = rb.at(12, 12);
        CHECK(pMask[0] > 230);
        CHECK(pMask[1] < 20);
        const auto pCol = rb.at(42, 12);
        CHECK(pCol[0] < 20);
        CHECK(pCol[1] > 110);
        CHECK(pCol[2] > 230);
        const auto pTga = rb.at(72, 12);
        CHECK(pTga[0] > 85);
        CHECK(pTga[0] < 115);
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(Renderer_StencilClipMaskBorderRadiusAndOverflow, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    {
        Rgui::WgpuRenderer renderer(*dev);
        Rgui::RmlSession session(&renderer);
        const char* rml = "<rml><head><style>"
                          "body{margin:0;background:#101010;}div{display:block;}"
                          ".clip{width:80px;height:80px;border-radius:30px;overflow:hidden;background:#000;}"
                          ".inner{width:80px;height:80px;background:#00ff00;}"
                          "</style></head><body><div class='clip'><div class='inner'></div></div></body></rml>";
        const auto rb = renderAndReadback(*dev, renderer, 96, 96, rml, {16.f / 255.f, 16.f / 255.f, 16.f / 255.f, 1});
        const auto corner = rb.at(2, 2);
        const auto center = rb.at(40, 40);
        CHECK(corner[0] < 30);
        CHECK(corner[1] < 30);
        CHECK(center[1] > 230);
        CHECK(center[0] < 20);
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(Renderer_LayersOpacityFiltersAndGradients, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    {
        Rgui::WgpuRenderer renderer(*dev);
        Rgui::RmlSession session(&renderer);
        const char* rml = "<rml><head><style>"
                          "body{margin:0;background:#000;}"
                          ".op{position:absolute;left:0px;top:0px;width:32px;height:32px;background:#fff;opacity:0.5;}"
                          ".bgL{position:absolute;left:40px;top:0px;width:20px;height:32px;background:#ff0000;}"
                          ".bgR{position:absolute;left:60px;top:0px;width:20px;height:32px;background:#0000ff;}"
                          ".blur{position:absolute;left:45px;top:4px;width:30px;height:24px;backdrop-filter:blur(4px);}"
                          ".grad{position:absolute;left:0px;top:40px;width:80px;height:24px;decorator:linear-gradient("
                          "90deg, #ff0000, #0000ff);}"
                          ".shad{position:absolute;left:8px;top:72px;width:24px;height:16px;background:#fff;filter:"
                          "drop-shadow(#00ff00 6px 6px 2px);}"
                          "</style></head><body>"
                          "<div class='op'></div><div class='bgL'></div><div class='bgR'></div><div class='blur'></div>"
                          "<div class='grad'></div><div class='shad'></div></body></rml>";
        const auto rb = renderAndReadback(*dev, renderer, 96, 104, rml, {0, 0, 0, 1});
        const auto opPx = rb.at(16, 16);
        CHECK(opPx[0] > 105);
        CHECK(opPx[0] < 150);

        const auto seamPx = rb.at(60, 16);
        CHECK(seamPx[0] > 20);
        CHECK(seamPx[2] > 20);

        const auto gradL = rb.at(4, 52), gradR = rb.at(76, 52);
        CHECK(gradL[0] > 180);
        CHECK(gradL[2] < 80);
        CHECK(gradR[2] > 180);
        CHECK(gradR[0] < 80);

        const auto shPx = rb.at(28, 90);
        CHECK(shPx[1] > 40);
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(Renderer_ExternalTextureAlphaModesAndLifecycle, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    {
        Rgui::Runtime runtime(*dev);
        auto makeTex = [&](std::array<uint8_t, 4> px) {
            auto t = std::make_unique<Wgpu::Texture>(
                *dev,
                Wgpu::TextureDesc{2, 2, 1, 1, Wgpu::TextureFormat::RGBA8Unorm,
                                  Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination, "ext"});
            std::array<uint8_t, 16> data{};
            for (size_t i = 0; i < 4; ++i) std::memcpy(data.data() + i * 4, px.data(), 4);
            WGPUTexelCopyTextureInfo dst{.texture = t->native(), .aspect = WGPUTextureAspect_All};
            WGPUTexelCopyBufferLayout lo{.bytesPerRow = 8, .rowsPerImage = 2};
            WGPUExtent3D ext{2, 2, 1};
            wgpuQueueWriteTexture(dev->queue(), &dst, data.data(), 16, &lo, &ext);
            return t;
        };
        auto tOpq = makeTex({20, 200, 40, 0});
        auto tStr = makeTex({200, 0, 0, 128});
        auto tPre = makeTex({100, 0, 100, 128});

        const auto hOpq = runtime.registerTexture(tOpq->view(), 2, 2, Rgui::AlphaMode::Opaque);
        const auto hStr = runtime.registerTexture(tStr->view(), 2, 2, Rgui::AlphaMode::Straight);
        const auto hPre = runtime.registerTexture(tPre->view(), 2, 2, Rgui::AlphaMode::Premultiplied);
        CHECK(hOpq != 0);
        CHECK(hStr != 0);
        CHECK(hPre != 0);
        CHECK(runtime.textureRevision() == 3);

        const std::string rml =
            "<rml><head><style>body{margin:0;background:#000;}"
            "img{display:block;position:absolute;top:0px;width:16px;height:16px;}</style></head><body>"
            "<img src='external://" +
            std::to_string(hOpq) +
            "' style='left:0px;'/>"
            "<img src='external://" +
            std::to_string(hStr) +
            "' style='left:20px;'/>"
            "<img src='external://" +
            std::to_string(hPre) + "' style='left:40px;'/></body></rml>";
        const auto rb1 = renderAndReadback(*dev, runtime.renderer(), 64, 24, rml, {0, 0, 0, 1});
        const auto pOpq = rb1.at(8, 8);
        CHECK(pOpq[0] < 35);
        CHECK(pOpq[1] > 180);
        CHECK(pOpq[2] < 55);
        const auto pStr = rb1.at(28, 8);
        CHECK(pStr[0] > 85);
        CHECK(pStr[0] < 115);
        CHECK(pStr[1] < 15);
        const auto pPre = rb1.at(48, 8);
        CHECK(pPre[0] > 85);
        CHECK(pPre[0] < 115);
        CHECK(pPre[2] > 85);

        // Resize update & safe unregister lifecycle (fallback to white/clean without errors)
        auto tOpq2 = makeTex({10, 40, 220, 0});
        runtime.updateTexture(hOpq, tOpq2->view(), 2, 2);
        CHECK(runtime.textureRevision() == 4);
        tOpq.reset(); // old view destroyed safely after update
        const auto rb2 = renderAndReadback(*dev, runtime.renderer(), 64, 24, rml, {0, 0, 0, 1});
        CHECK(rb2.at(8, 8)[2] > 200);

        runtime.unregisterTexture(hOpq);
        runtime.unregisterTexture(hStr);
        runtime.unregisterTexture(hPre);
        CHECK(runtime.textureRevision() == 7);
        const auto rb3 = renderAndReadback(*dev, runtime.renderer(), 64, 24, rml, {0, 0, 0, 1});
        CHECK(rb3.at(8, 8)[0] > 230); // safe white fallback after unregister
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(Renderer_ScreenshotOffscreenFormatsAndCrop, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    TempDir tmp("rgui_f6");
    {
        Rgui::WgpuRenderer renderer(*dev);
        Rgui::RmlSession session(&renderer);
        Rml::Context* ctx = Rml::CreateContext("shot", {80, 60});
        Rml::ElementDocument* doc = ctx->LoadDocumentFromMemory(
            "<rml><head><style>body{margin:0;background:#102030;}"
            ".box{position:absolute;left:10px;top:12px;width:40px;height:30px;background:#e04020;}</style></head>"
            "<body><div class='box'></div></body></rml>");
        doc->Show();
        ctx->Update();

        for (const char* ext : {".png", ".jpg", ".bmp", ".tga"}) {
            const auto out = tmp.path / (std::string("cap") + ext);
            renderer.captureToFile(*ctx, out, {10, 12, 40, 30});
            REQUIRE(std::filesystem::exists(out));
            CHECK(std::filesystem::file_size(out) > 16);
        }
        Rml::Vector2i d{};
        const auto h = renderer.LoadTexture(d, (tmp.path / "cap.png").string());
        CHECK(h != 0);
        CHECK(d.x == 40);
        CHECK(d.y == 30);
        renderer.ReleaseTexture(h);

        bool threw = false;
        try {
            renderer.captureToFile(*ctx, tmp.path / "bad.gif");
        } catch (const Lattice::ExceptionBase&) { threw = true; }
        CHECK(threw);

        doc->Close();
        Rml::RemoveContext("shot");
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(ThemeSync_TokensCacheSharedSheetsAndCyrillicFonts, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto dev = tryCreateDevice(instance);
    const uint64_t err0 = Wgpu::errorCount();
    const size_t res0 = dev->resources().size();
    {
        Rgui::WgpuRenderer renderer(*dev);
        Rgui::RmlSession session(&renderer);
        Lattice::Context lctx;
        Rgui::ThemeSync sync;

        // Verify unbound tokens + light vs dark shift
        const auto& darkTokens = sync.tokens();
        CHECK(darkTokens.vars.size() >= 21);
        auto& sys = Lattice::TextTheme::system();
        const auto origBg = *sys.findStyle("bg");
        sys.style(sys.find("bg")) = Lattice::TextStyle::rgb(0xf4f4f6);
        CHECK(sync.sync(session));
        CHECK(sync.tokens().clearColor[0] > 0.8f);
        sys.style(sys.find("bg")) = origBg;
        sync.sync(session);

        // Verify bound /Theme tree (no add_deps("Theme"))
        const auto rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
        const auto themeId = lctx.nodes.factory.folder(rootId, "Theme");
        const auto palId = lctx.nodes.factory.folder(themeId, "palette");
        const auto styleId = lctx.nodes.factory.folder(themeId, "style");
        std::string font = "sans-serif", fontMono = "monospace";
        int64_t fontSize = 14, scale = 125;
        std::string acc = "#33aa77", stylePath = Rgui::RmlSession::resolveConfig("compact.css").string();
        Lattice::NodeBuild tb{themeId, lctx.nodes};
        tb.param("font", font);
        tb.param("font_mono", fontMono);
        tb.param("font_size", fontSize);
        tb.param("scale", scale);
        Lattice::NodeBuild pb{palId, lctx.nodes};
        pb.param("acc", acc);
        Lattice::NodeBuild sb{styleId, lctx.nodes};
        sb.param("path", stylePath);

        sync.bind(tb.tree(), tb.exports(), rootId);
        CHECK(sync.sync(session));
        CHECK(sync.fontSize() == 14);
        CHECK(sync.scaleFactor() > 1.2f);

        // Shared StyleSheetContainer & in-memory CSS cache
        const auto sheets = sync.buildSheetList({});
        const auto s1 = sync.sharedStylesheet(sheets);
        const size_t readsAfterFirst = sync.cssDiskReads();
        const auto s2 = sync.sharedStylesheet(sheets);
        REQUIRE(s1 != nullptr);
        CHECK(s1.get() == s2.get());
        CHECK(sync.cssDiskReads() == readsAfterFirst);
        sync.reload();
        const auto s3 = sync.sharedStylesheet(sheets);
        CHECK(s3 != nullptr);
        CHECK(sync.cssDiskReads() > readsAfterFirst);

        // Cyrillic glyph rendering
        const auto rb = renderAndReadback(*dev, renderer, 240, 48,
                                          "<rml><head><style>body{margin:0;background:#000;color:#fff;"
                                          "font-size:20dp;}</style></head>"
                                          "<body><div>Привет, LatticeLab!</div></body></rml>",
                                          {0, 0, 0, 1}, s3);
        int lit = 0;
        for (uint32_t y = 0; y < 48; ++y)
            for (uint32_t x = 0; x < 240; ++x)
                if (rb.at(x, y)[0] > 80) ++lit;
        CHECK(lit > 30);
    }
    CHECK(Wgpu::errorCount() == err0);
    CHECK(dev->resources().size() == res0);
}

TEST(Stage_FramePacingSkipsIdleAndTracksMetrics, Lattice::Fixture) {
    Rgui::FramePacer pacer;
    const auto t0 = Rgui::FramePacer::Clock::now();
    const double inf = std::numeric_limits<double>::infinity();

    CHECK(pacer.shouldRender(false, 1, 0, inf, t0));
    pacer.recordRendered(0.5, 2.0, 1, 0, inf, t0);
    CHECK(pacer.metrics().renderedFrames == 1);
    CHECK(pacer.metrics().peakMs >= 2.0);

    CHECK(!pacer.shouldRender(false, 1, 0, inf, t0));
    pacer.recordSkipped(0.1);
    CHECK(pacer.metrics().skippedFrames == 1);

    CHECK(pacer.shouldRender(true, 1, 0, inf, t0));
    CHECK(pacer.shouldRender(false, 2, 0, inf, t0));
    CHECK(pacer.shouldRender(false, 1, 1, inf, t0));

    pacer.markDirty();
    CHECK(pacer.shouldRender(false, 1, 0, inf, t0));
    pacer.recordRendered(0.4, 1.0, 1, 0, 0.01, t0);
    CHECK(!pacer.shouldRender(false, 1, 0, 0.01, t0 + std::chrono::milliseconds(2)));
    CHECK(pacer.shouldRender(false, 1, 0, 0.01, t0 + std::chrono::milliseconds(15)));

    pacer.resetPeak();
    CHECK(pacer.metrics().peakMs == 0.0);
}
