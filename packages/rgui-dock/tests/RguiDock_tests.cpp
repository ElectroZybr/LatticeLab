#include <RmlUi/Core.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <unordered_set>
#include <vector>

#include <lattice-test/Tests.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/WelcomeView.hpp>
#include <rgui/WgpuRenderer.hpp>
#include <rguidock/Dock.hpp>
#include <rguidock/GroupBounds.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

namespace {

void writeTga(const char* path, uint32_t width, uint32_t height, const std::vector<std::byte>& rgba,
              uint32_t bytesPerRow) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return;
    uint8_t header[18]{};
    header[2] = 2;
    header[12] = static_cast<uint8_t>(width & 0xFF);
    header[13] = static_cast<uint8_t>((width >> 8) & 0xFF);
    header[14] = static_cast<uint8_t>(height & 0xFF);
    header[15] = static_cast<uint8_t>((height >> 8) & 0xFF);
    header[16] = 32;
    header[17] = 0x20;
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    std::vector<uint8_t> row(width * 4);
    for (uint32_t y = 0; y < height; ++y) {
        const auto* src = reinterpret_cast<const uint8_t*>(rgba.data() + y * bytesPerRow);
        for (uint32_t x = 0; x < width; ++x) {
            row[x * 4 + 0] = src[x * 4 + 2];
            row[x * 4 + 1] = src[x * 4 + 1];
            row[x * 4 + 2] = src[x * 4 + 0];
            row[x * 4 + 3] = src[x * 4 + 3];
        }
        out.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(row.size()));
    }
}

} // namespace

TEST(RguiDock_GroupBoundsClampsMinimumAndNeighbors, Lattice::Fixture) {
    using RguiDock::GroupBounds;
    std::vector<GroupBounds> groups{
        {.sides = {0.0, 0.0, 0.25, 1.0}, .moves = {false, false, true, false}},
        {.sides = {0.25, 0.0, 1.0, 1.0}, .moves = {true, false, false, false}},
    };
    const auto range = RguiDock::groupSideRange(groups, 0, 0.1);
    CHECK(range[0] >= 0.099 && range[0] <= 0.101);
    CHECK(range[1] >= 0.899 && range[1] <= 0.901);
}

TEST(RguiDock_RendersThreeGroupWorkspaceToOffscreenTexture, Lattice::Fixture) {
    Wgpu::Instance instance;
    Wgpu::Device device(instance);
    const uint64_t initialErrors = Wgpu::errorCount();
    const size_t initialResources = device.resources().size();

    constexpr uint32_t width = 960;
    constexpr uint32_t height = 540;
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
                                      .label = "rgui-dock/test-target"});

        Rml::Context* ctx = Rml::CreateContext("dock-test", Rml::Vector2i(width, height));
        REQUIRE(ctx != nullptr);
        Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveAsset("window.rml").string());
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveAsset("base.rcss"));
        Rml::Element* content = doc->GetElementById("rgui-content");
        REQUIRE(content != nullptr);

        RguiDock::PlaceholderView explorerView("Explorer");
        Rgui::WelcomeView welcomeView;
        RguiDock::PlaceholderView sceneView("Scene");
        RguiDock::PlaceholderView outputView("Output");

        RguiDock::Panel pExplorer{.name = "explorer", .title = "Explorer", .view = &explorerView};
        RguiDock::Panel pWelcome{.name = "welcome", .title = "Welcome", .view = &welcomeView};
        RguiDock::Panel pScene{.name = "scene", .title = "Scene", .view = &sceneView};
        RguiDock::Panel pOutput{.name = "output", .title = "Output", .view = &outputView};

        RguiDock::Group gNav{.name = "navigation",
                             .active = "explorer",
                             .left = 0.0,
                             .top = 0.0,
                             .right = 0.22,
                             .bottom = 1.0,
                             .tabs = "title",
                             .edge = "top",
                             .panels = {&pExplorer}};
        RguiDock::Group gWs{.name = "workspace",
                            .active = "welcome",
                            .left = 0.22,
                            .top = 0.0,
                            .right = 1.0,
                            .bottom = 0.72,
                            .tabs = "standard",
                            .edge = "top",
                            .panels = {&pWelcome, &pScene}};
        RguiDock::Group gAct{.name = "activity",
                             .active = "output",
                             .left = 0.22,
                             .top = 0.72,
                             .right = 1.0,
                             .bottom = 1.0,
                             .tabs = "standard",
                             .edge = "top",
                             .panels = {&pOutput}};

        RguiDock::Dock dock;
        dock.setGroups({&gNav, &gWs, &gAct});
        Rgui::attachStylesheet(*content, dock.stylesheet());
        dock.mount(*content);
        doc->Show();
        dock.update(0.016f);
        ctx->Update();
        renderer.renderFrame(target.view(), Wgpu::TextureFormat::RGBA8Unorm, width, height, *ctx);

        Wgpu::Buffer readback(
            device, Wgpu::BufferDesc{.size = pixels.size(),
                                     .usage = Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource,
                                     .label = "rgui-dock/test-readback"});
        Wgpu::CommandList copy(device);
        WGPUTexelCopyTextureInfo src{
            .texture = target.native(), .mipLevel = 0, .origin = {0, 0, 0}, .aspect = WGPUTextureAspect_All};
        WGPUTexelCopyBufferInfo dst{.layout = {.offset = 0, .bytesPerRow = bytesPerRow, .rowsPerImage = height},
                                    .buffer = readback.native()};
        WGPUExtent3D extent{width, height, 1};
        wgpuCommandEncoderCopyTextureToBuffer(copy.encoder(), &src, &dst, &extent);
        copy.submit();
        device.readBuffer(readback, 0, pixels);

        dock.unmount();
        doc->Close();
        Rml::RemoveContext("dock-test");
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
    CHECK(colors.size() > 16);

    if (const char* outPath = std::getenv("RGUI_DOCK_TEST_OUT"); outPath && *outPath)
        writeTga(outPath, width, height, pixels, bytesPerRow);
}

TEST(RguiDock_SplitterDragResizesGroupsAndUpdatesCrossSplitter, Lattice::Fixture) {
    Wgpu::Instance instance;
    Wgpu::Device device(instance);
    constexpr int width = 960;
    constexpr int height = 540;

    Rgui::WgpuRenderer renderer(device);
    Rgui::RmlSession session(&renderer);

    Rml::Context* ctx = Rml::CreateContext("dock-drag-test", Rml::Vector2i(width, height));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveAsset("window.rml").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveAsset("base.rcss"));
    Rml::Element* content = doc->GetElementById("rgui-content");
    REQUIRE(content != nullptr);

    RguiDock::PlaceholderView explorerView("Explorer");
    Rgui::WelcomeView welcomeView;
    RguiDock::PlaceholderView outputView("Output");

    RguiDock::Panel pExplorer{.name = "explorer", .title = "Explorer", .view = &explorerView};
    RguiDock::Panel pWelcome{.name = "welcome", .title = "Welcome", .view = &welcomeView};
    RguiDock::Panel pOutput{.name = "output", .title = "Output", .view = &outputView};

    RguiDock::Group gNav{.name = "navigation",
                         .active = "explorer",
                         .left = 0.0,
                         .top = 0.0,
                         .right = 0.22,
                         .bottom = 1.0,
                         .tabs = "title",
                         .edge = "top",
                         .panels = {&pExplorer}};
    RguiDock::Group gWs{.name = "workspace",
                        .active = "welcome",
                        .left = 0.22,
                        .top = 0.0,
                        .right = 1.0,
                        .bottom = 0.72,
                        .tabs = "standard",
                        .edge = "top",
                        .panels = {&pWelcome}};
    RguiDock::Group gAct{.name = "activity",
                         .active = "output",
                         .left = 0.22,
                         .top = 0.72,
                         .right = 1.0,
                         .bottom = 1.0,
                         .tabs = "standard",
                         .edge = "top",
                         .panels = {&pOutput}};

    RguiDock::Dock dock;
    dock.setGroups({&gNav, &gWs, &gAct});
    Rgui::attachStylesheet(*content, dock.stylesheet());
    dock.mount(*content);
    doc->Show();
    dock.update(0.016f);
    ctx->Update();

    auto* root = doc->QuerySelector(".dock-root");
    REQUIRE(root != nullptr);
    CHECK(std::abs(root->GetClientWidth() - float(width)) < 1.0f);
    CHECK(std::abs(root->GetClientHeight() - float(height)) < 1.0f);

    // Drag vertical splitter from 0.22*960 to x=400.
    const int vx0 = static_cast<int>(0.22 * width);
    ctx->ProcessMouseMove(vx0, height / 2, 0);
    ctx->ProcessMouseButtonDown(0, 0);
    ctx->ProcessMouseMove(400, height / 2, 0);
    ctx->ProcessMouseButtonUp(0, 0);
    ctx->Update();

    const double expectedX = 400.0 / double(width);
    CHECK(std::abs(gNav.right - expectedX) < 0.005);
    CHECK(std::abs(gWs.left - expectedX) < 0.005);
    CHECK(std::abs(gAct.left - expectedX) < 0.005);

    auto* hSplitter = doc->QuerySelector(".dock-splitter-h");
    REQUIRE(hSplitter != nullptr);
    CHECK(std::abs(hSplitter->GetAbsoluteLeft() - 400.0f) < 2.0f);

    // Drag horizontal splitter from 0.72*540 to y=250 at x=600.
    const int hy0 = static_cast<int>(0.72 * height);
    ctx->ProcessMouseMove(600, hy0, 0);
    ctx->ProcessMouseButtonDown(0, 0);
    ctx->ProcessMouseMove(600, 250, 0);
    ctx->ProcessMouseButtonUp(0, 0);
    ctx->Update();

    const double expectedY = 250.0 / double(height);
    CHECK(std::abs(gWs.bottom - expectedY) < 0.005);
    CHECK(std::abs(gAct.top - expectedY) < 0.005);

    // Further pointer movement after mouseup must not alter group geometry.
    ctx->ProcessMouseMove(700, 100, 0);
    ctx->Update();
    CHECK(std::abs(gNav.right - expectedX) < 0.005);
    CHECK(std::abs(gWs.bottom - expectedY) < 0.005);

    dock.unmount();
    doc->Close();
    Rml::RemoveContext("dock-drag-test");
}
