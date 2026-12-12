#include <RmlUi/Core.h>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <lattice-test/Tests.hpp>
#include <rgui/InputMap.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/WelcomeView.hpp>
#include <rgui/WgpuRenderer.hpp>
#include <unordered_set>
#include <vector>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

namespace {

void writeTga(const char* path, uint32_t width, uint32_t height, const std::vector<std::byte>& rgba,
              uint32_t bytesPerRow) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return;
    uint8_t header[18]{};
    header[2] = 2; // uncompressed true-color
    header[12] = static_cast<uint8_t>(width & 0xFF);
    header[13] = static_cast<uint8_t>((width >> 8) & 0xFF);
    header[14] = static_cast<uint8_t>(height & 0xFF);
    header[15] = static_cast<uint8_t>((height >> 8) & 0xFF);
    header[16] = 32;
    header[17] = 0x20; // top-left origin
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    std::vector<uint8_t> row(width * 4);
    for (uint32_t y = 0; y < height; ++y) {
        const auto* src = reinterpret_cast<const uint8_t*>(rgba.data() + y * bytesPerRow);
        for (uint32_t x = 0; x < width; ++x) {
            row[x * 4 + 0] = src[x * 4 + 2]; // B
            row[x * 4 + 1] = src[x * 4 + 1]; // G
            row[x * 4 + 2] = src[x * 4 + 0]; // R
            row[x * 4 + 3] = src[x * 4 + 3]; // A
        }
        out.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
    }
}

} // namespace

TEST(Rgui_RendersDocumentToOffscreenTextureCleanly, Lattice::Fixture) {
    Wgpu::Instance instance;
    Wgpu::Device device(instance);
    const uint64_t initialErrors = Wgpu::errorCount();
    const size_t initialResources = device.resources().size();

    constexpr uint32_t width = 640;
    constexpr uint32_t height = 360;
    constexpr uint32_t bytesPerRow = ((width * 4 + 255) / 256) * 256;
    std::vector<std::byte> pixels(bytesPerRow * height);

    {
        Rgui::WgpuRenderer renderer(device);
        Rgui::RmlSession session(&renderer);

        Wgpu::Texture target(
            device, Wgpu::TextureDesc{.width = width,
                                      .height = height,
                                      .format = Wgpu::TextureFormat::RGBA8Unorm,
                                      .usage = Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource,
                                      .label = "rgui/test-target"});

        Rml::Context* ctx = Rml::CreateContext("test", Rml::Vector2i(width, height));
        REQUIRE(ctx != nullptr);
        const auto docPath = Rgui::RmlSession::resolveAsset("window.rml");
        Rml::ElementDocument* doc = ctx->LoadDocument(docPath.string());
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveAsset("base.rcss"));
        Rml::Element* content = doc->GetElementById("rgui-content");
        REQUIRE(content != nullptr);

        Rgui::WelcomeView welcome;
        Rgui::attachStylesheet(*content, welcome.stylesheet());
        welcome.mount(*content);
        doc->Show();
        ctx->Update();
        renderer.renderFrame(target.view(), Wgpu::TextureFormat::RGBA8Unorm, width, height, *ctx);

        Wgpu::Buffer readback(
            device, Wgpu::BufferDesc{.size = pixels.size(),
                                     .usage = Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource,
                                     .label = "rgui/test-readback"});
        Wgpu::CommandList copy(device);
        WGPUTexelCopyTextureInfo src{
            .texture = target.native(), .mipLevel = 0, .origin = {0, 0, 0}, .aspect = WGPUTextureAspect_All};
        WGPUTexelCopyBufferInfo dst{.layout = {.offset = 0, .bytesPerRow = bytesPerRow, .rowsPerImage = height},
                                    .buffer = readback.native()};
        WGPUExtent3D extent{width, height, 1};
        wgpuCommandEncoderCopyTextureToBuffer(copy.encoder(), &src, &dst, &extent);
        copy.submit();
        device.readBuffer(readback, 0, pixels);

        welcome.unmount();
        doc->Close();
        Rml::RemoveContext("test");
    }

    CHECK(Wgpu::errorCount() == initialErrors);
    CHECK(device.resources().size() == initialResources);

    std::unordered_set<uint32_t> colors;
    for (uint32_t y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const uint8_t*>(pixels.data() + y * bytesPerRow);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t rgba = (uint32_t(row[x * 4 + 0]) << 24) | (uint32_t(row[x * 4 + 1]) << 16) |
                                  (uint32_t(row[x * 4 + 2]) << 8) | uint32_t(row[x * 4 + 3]);
            colors.insert(rgba);
        }
    }
    // Background + card + border + accent bar + anti-aliased FreeType text produce many distinct colors.
    CHECK(colors.size() > 8);

    if (const char* outPath = std::getenv("RGUI_TEST_OUT"); outPath && *outPath)
        writeTga(outPath, width, height, pixels, bytesPerRow);
}

TEST(Rgui_InputMapCoversKeysModsAndCursors, Lattice::Fixture) {
    using namespace Rml::Input;
    CHECK(Rgui::toRmlKey("KeyA") == KI_A);
    CHECK(Rgui::toRmlKey("KeyZ") == KI_Z);
    CHECK(Rgui::toRmlKey("Digit5") == KI_5);
    CHECK(Rgui::toRmlKey("Enter") == KI_RETURN);
    CHECK(Rgui::toRmlKey("Backspace") == KI_BACK);
    CHECK(Rgui::toRmlKey("ArrowLeft") == KI_LEFT);
    CHECK(Rgui::toRmlKey("F12") == KI_F12);
    CHECK(Rgui::toRmlKey("UnknownKey") == KI_UNKNOWN);

    const int mods = Rgui::toRmlMods(WindowMod::Ctrl | WindowMod::Shift | WindowMod::Alt);
    CHECK((mods & KM_CTRL) != 0);
    CHECK((mods & KM_SHIFT) != 0);
    CHECK((mods & KM_ALT) != 0);
    CHECK((mods & KM_META) == 0);

    CHECK(Rgui::toWindowCursor("pointer") == WindowCursor::Pointer);
    CHECK(Rgui::toWindowCursor("text") == WindowCursor::IBeam);
    CHECK(Rgui::toWindowCursor("ew-resize") == WindowCursor::ResizeEW);
    CHECK(Rgui::toWindowCursor("ns-resize") == WindowCursor::ResizeNS);
    CHECK(Rgui::toWindowCursor("default") == WindowCursor::Arrow);
}
