#include <RmlUi/Core.h>
#include <RmlUi/Core/Input.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <memory>
#include <unordered_set>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <lattice-test/Tests.hpp>
#include <rgui-dock/Dock.hpp>
#include <rgui/EventScope.hpp>
#include <rgui-dock/GroupBounds.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ThemeStyle.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/WelcomeView.hpp>
#include <rgui/WgpuRenderer.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>

namespace {

struct TestHost final : Rgui::PanelHost {
    Rml::ElementDocument* doc = nullptr;
    std::function<void()> menuAction;
    explicit TestHost(Rml::ElementDocument* d) : doc(d) {}
    void attachStylesheet(const std::filesystem::path& file) override {
        if (doc) Rgui::attachStylesheet(*doc, file);
    }
    void openContextMenu(glm::vec2, std::span<const Rgui::ContextMenuItem> items) override {
        menuAction = items.front().onSelect;
    }
};

std::unique_ptr<Wgpu::Device> tryCreateDevice(Wgpu::Instance& instance) {
    try {
        return std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    return nullptr;
}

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
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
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
        Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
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
        TestHost host{doc};
        host.attachStylesheet(dock.stylesheet());
        dock.mount(*content, host);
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
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    constexpr int width = 960;
    constexpr int height = 540;

    Rgui::WgpuRenderer renderer(device);
    Rgui::RmlSession session(&renderer);

    Rml::Context* ctx = Rml::CreateContext("dock-drag-test", Rml::Vector2i(width, height));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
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
    TestHost host{doc};
    host.attachStylesheet(dock.stylesheet());
    dock.mount(*content, host);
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

TEST(RguiDock_PinwheelLinkClassesAndThroughShift, Lattice::Fixture) {
    using namespace RguiDock;
    // Pinwheel: 4 groups meeting around x=0.5 with two independent link classes.
    std::vector<GroupBounds> gs{
        {.sides = {0.0, 0.0, 0.5, 0.5}, .linkGroup = {-1, -1, 10, -1}},
        {.sides = {0.5, 0.0, 1.0, 0.5}, .linkGroup = {10, -1, -1, -1}},
        {.sides = {0.0, 0.5, 0.5, 1.0}, .linkGroup = {-1, -1, 20, -1}},
        {.sides = {0.5, 0.5, 1.0, 1.0}, .linkGroup = {20, -1, -1, -1}},
    };
    const auto sp = collectSplitters(gs, DragMode::Line);
    REQUIRE(sp.size() >= 3);
    size_t topIdx = 0;
    for (size_t i = 0; i < sp.size(); ++i)
        if (sp[i].axis == 0 && std::abs(sp[i].pos - 0.5) < 1e-4 && sp[i].start < 0.1) topIdx = i;

    const auto lineGrab = buildGrab(gs, sp, topIdx, 0.25, DragMode::Line, 0.08);
    CHECK(lineGrab.edges.size() == 2);
    const auto lineRes = applyDrag(gs, lineGrab, 0.65, DragMode::Line);
    CHECK(std::abs(lineRes.appliedPos - 0.65) < 1e-6);
    CHECK(lineRes.moved.size() == 2);

    const auto throughGrab = buildGrab(gs, sp, topIdx, 0.25, DragMode::Through, 0.08);
    CHECK(throughGrab.edges.size() == 4);
    const auto throughRes = applyDrag(gs, throughGrab, 0.65, DragMode::Through);
    CHECK(throughRes.moved.size() == 4);
}

TEST(RguiDock_CtrlTearDetachesAndPartingMovesOnlyShrinkingSide, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    Rgui::WgpuRenderer renderer(device);
    Rgui::RmlSession session(&renderer);
    constexpr int W = 800, H = 400;
    Rml::Context* ctx = Rml::CreateContext("dock-tear-test", Rml::Vector2i(W, H));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rml::Element* content = doc->GetElementById("rgui-content");
    REQUIRE(content != nullptr);

    Lattice::Context lctx;
    const Lattice::NodeId rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "root");
    RguiDock::Group* leftGrp = nullptr;
    RguiDock::Group* rightGrp = nullptr;
    RguiDock::Dock* dockPtr = nullptr;

    {
        Lattice::NodeBuild root{rootId, lctx.nodes};
        auto mkGrp = [&](std::string_view name, double l, double r) {
            auto g = root.emplace<RguiDock::Group>(name);
            g->name = std::string(name);
            g->left = l;
            g->right = r;
            g->nodePath = "/" + std::string(name);
            g.param("left", &RguiDock::Group::left).range(0.0, 1.0);
            g.param("right", &RguiDock::Group::right).range(0.0, 1.0);
            g.param("top", &RguiDock::Group::top).range(0.0, 1.0);
            g.param("bottom", &RguiDock::Group::bottom).range(0.0, 1.0);
            auto ex = root.exports();
            for (int s = 0; s < 4; ++s) g->sideExports[s] = ex.find(g.id(), RguiDock::GroupSides[s]);
            return g;
        };
        auto lNode = mkGrp("left", 0.0, 0.3);
        auto rNode = mkGrp("right", 0.3, 1.0);
        leftGrp = lNode.get();
        rightGrp = rNode.get();
        (void)root.exports().link(rightGrp->sideExports[0], "/left/right");
        auto dock = root.construct<RguiDock::Dock, Rgui::ViewAPI>(root.exports());
        dockPtr = dock.get();
    }
    REQUIRE(leftGrp != nullptr);
    REQUIRE(rightGrp != nullptr);
    REQUIRE(dockPtr != nullptr);

    RguiDock::PlaceholderView vL("Left"), vR("Right");
    RguiDock::Panel pL{.name = "l", .title = "L", .view = &vL};
    RguiDock::Panel pR{.name = "r", .title = "R", .view = &vR};
    leftGrp->panels = {&pL};
    rightGrp->panels = {&pR};

    dockPtr->setGroups({leftGrp, rightGrp});
    TestHost host{doc};
    host.attachStylesheet(dockPtr->stylesheet());
    dockPtr->mount(*content, host);
    doc->Show();
    dockPtr->update(0.016f);
    ctx->Update();

    Lattice::ExportsView exports{lctx.nodes};
    REQUIRE(exports.link(rightGrp->sideExports[0]) != nullptr);

    // Ctrl+drag right from 0.3*800=240 to 400 (0.5): right group shrinks, left stays 0.3, link breaks.
    ctx->ProcessMouseMove(240, H / 2, Rml::Input::KM_CTRL);
    ctx->ProcessMouseButtonDown(0, Rml::Input::KM_CTRL);
    ctx->ProcessMouseMove(400, H / 2, Rml::Input::KM_CTRL);
    ctx->ProcessMouseButtonUp(0, Rml::Input::KM_CTRL);
    ctx->Update();

    CHECK(std::abs(leftGrp->right - 0.3) < 0.005);
    CHECK(std::abs(rightGrp->left - 0.5) < 0.005);
    CHECK(exports.link(rightGrp->sideExports[0]) == nullptr);
    const auto region = dockPtr->underlayRegion({W, H});
    CHECK(region.size.x > 0);
    CHECK(region.size.y == H);

    dockPtr->unmount();
    doc->Close();
    Rml::RemoveContext("dock-tear-test");
    lctx.nodes.ops.destroyBranch(rootId);
}

TEST(RguiDock_CornerDragAndSnapPx, Lattice::Fixture) {
    using namespace RguiDock;
    std::vector<GroupBounds> gs{
        {.sides = {0.0, 0.0, 0.4, 0.5}},
        {.sides = {0.4, 0.0, 1.0, 0.5}},
        {.sides = {0.0, 0.5, 0.4, 1.0}},
        {.sides = {0.4, 0.5, 1.0, 1.0}},
    };
    const auto sp = collectSplitters(gs, DragMode::Line);
    const auto corners = collectCorners(sp);
    REQUIRE(corners.size() == 1);
    CHECK(std::abs(corners[0].x - 0.4) < 1e-4);
    CHECK(std::abs(corners[0].y - 0.5) < 1e-4);

    const auto gx = buildGrab(gs, sp, corners[0].xIndex, corners[0].y, DragMode::Line, 0.08);
    const auto gy = buildGrab(gs, sp, corners[0].yIndex, corners[0].x, DragMode::Line, 0.08);
    CHECK(std::abs(applyDrag(gs, gx, 0.99, DragMode::Line).appliedPos - 0.92) < 1e-4);
    CHECK(std::abs(applyDrag(gs, gy, 0.02, DragMode::Line).appliedPos - 0.08) < 1e-4);

    // Snap to neighbor/border within reach, skipping tear origin in Tear mode.
    std::vector<GroupBounds> snapGs{
        {.sides = {0.0, 0.0, 0.3, 1.0}},
        {.sides = {0.5, 0.0, 1.0, 1.0}},
    };
    const auto ssp = collectSplitters(snapGs, DragMode::Line);
    const auto sgrab = buildGrab(snapGs, ssp, 1, 0.5, DragMode::Tear, 0.08);
    CHECK(std::abs(snapPosition(snapGs, sgrab, 0.31, 0.02, DragMode::Line, 0.5) - 0.3) < 1e-4);
    CHECK(std::abs(snapPosition(snapGs, sgrab, 0.49, 0.02, DragMode::Tear, 0.5) - 0.49) < 1e-4);
}

TEST(RguiDock_CollapsedFoldUnfoldAndRigidAxis, Lattice::Fixture) {
    struct CountingView final : Rgui::ViewAPI {
        int updates = 0;
        void mount(Rml::Element&, Rgui::PanelHost&) override {}
        void unmount() override {}
        void update(float) override { ++updates; }
    };
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    Rgui::WgpuRenderer renderer(device);
    Rgui::RmlSession session(&renderer);
    Rml::Context* ctx = Rml::CreateContext("dock-collapse-test", Rml::Vector2i(1000, 500));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rml::Element* content = doc->GetElementById("rgui-content");
    REQUIRE(content != nullptr);

    CountingView leftView, rightView;
    RguiDock::Panel pL{.name = "l", .title = "L", .view = &leftView};
    RguiDock::Panel pR{.name = "r", .title = "R", .view = &rightView};
    RguiDock::Group gL{.name = "left",
                       .active = "l",
                       .left = 0.0,
                       .top = 0.0,
                       .right = 0.25,
                       .bottom = 1.0,
                       .tabs = "standard",
                       .edge = "left",
                       .panels = {&pL}};
    RguiDock::Group gR{.name = "right",
                       .active = "r",
                       .left = 0.25,
                       .top = 0.0,
                       .right = 1.0,
                       .bottom = 1.0,
                       .tabs = "standard",
                       .edge = "top",
                       .panels = {&pR}};

    RguiDock::Dock dock;
    dock.setGroups({&gL, &gR});
    TestHost host{doc};
    host.attachStylesheet(dock.stylesheet());
    dock.mount(*content, host);
    doc->Show();
    dock.update(0.016f);
    ctx->Update();
    CHECK(leftView.updates == 1);
    CHECK(rightView.updates == 1);

    REQUIRE(dock.toggleCollapse(&gL));
    CHECK(gL.collapsed);
    CHECK(gL.right < 0.10);
    CHECK(std::abs(gR.left - gL.right) < 1e-4);

    // Collapsed view update is skipped; external uncollapse restores expandedSpan.
    dock.update(0.016f);
    CHECK(leftView.updates == 1);
    CHECK(rightView.updates == 2);

    // Rigid collapsed axis blocks splitter drag along X.
    std::vector<RguiDock::GroupBounds> rigid{
        {.sides = gL.sides(), .collapsedAxis = gL.edgeAxis()},
        {.sides = gR.sides(), .collapsedAxis = -1},
    };
    const auto sp = RguiDock::collectSplitters(rigid, RguiDock::DragMode::Line);
    REQUIRE(sp.size() == 1);
    const auto grab = RguiDock::buildGrab(rigid, sp, 0, 0.5, RguiDock::DragMode::Line, 0.08);
    CHECK(std::abs(grab.range[0] - grab.range[1]) < 1e-6);

    gL.collapsed = false;
    dock.update(0.016f);
    CHECK(std::abs(gL.right - 0.25) < 1e-4);
    CHECK(std::abs(gR.left - 0.25) < 1e-4);

    dock.unmount();
    doc->Close();
    Rml::RemoveContext("dock-collapse-test");
}

TEST(RguiDock_UnderlayRegionBboxOpaqueAndTransparent, Lattice::Fixture) {
    using namespace RguiDock;
    const glm::uvec2 full{1000, 500};
    // Full coverage -> zero underlay size.
    std::vector<GroupBounds> covered{{.sides = {0, 0, 0.5, 1}}, {.sides = {0.5, 0, 1, 1}}};
    auto r0 = computeUnderlayRegion(covered, full, true);
    CHECK(r0.opaquePanels);
    CHECK((r0.size == glm::uvec2{0, 0}));

    // Transparent / blur panels -> full size.
    auto r1 = computeUnderlayRegion(covered, full, false);
    CHECK(!r1.opaquePanels);
    CHECK((r1.offset == glm::uvec2{0, 0}));
    CHECK(r1.size == full);

    // Pinwheel with central gap [0.4..0.6, 0.4..0.6].
    std::vector<GroupBounds> hole{
        {.sides = {0.0, 0.0, 0.6, 0.4}},
        {.sides = {0.6, 0.0, 1.0, 0.6}},
        {.sides = {0.4, 0.6, 1.0, 1.0}},
        {.sides = {0.0, 0.4, 0.4, 1.0}},
    };
    auto r2 = computeUnderlayRegion(hole, full, true);
    CHECK((r2.offset == glm::uvec2{400, 200}));
    CHECK((r2.size == glm::uvec2{200, 100}));
}

TEST(RguiDock_TabModesEdgeModesAndEventScopeCleanup, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    const uint64_t initialErrors = Wgpu::errorCount();
    const size_t initialResources = device.resources().size();
    {
        Rgui::WgpuRenderer renderer(device);
        Rgui::RmlSession session(&renderer);
        Rml::Context* ctx = Rml::CreateContext("dock-modes-test", Rml::Vector2i(800, 600));
        REQUIRE(ctx != nullptr);
        Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
        Rml::Element* content = doc->GetElementById("rgui-content");
        REQUIRE(content != nullptr);

        RguiDock::PlaceholderView v1("One"), v2("Two"), v3("Three"), v4("Four"), v5("Five");
        RguiDock::Panel p1{"p1", "One", &v1}, p2{"p2", "Two", &v2}, p3{"p3", "Three", &v3}, p4{"p4", "Four", &v4},
            p5{"p5", "Five", &v5};
        RguiDock::Group g1{.name = "g1",
                           .active = "p1",
                           .left = 0,
                           .top = 0,
                           .right = 0.5,
                           .bottom = 0.5,
                           .tabs = "standard",
                           .edge = "top",
                           .panels = {&p1}};
        RguiDock::Group g2{.name = "g2",
                           .active = "p2",
                           .left = 0.5,
                           .top = 0,
                           .right = 1,
                           .bottom = 0.5,
                           .tabs = "icons",
                           .edge = "left",
                           .panels = {&p2}};
        RguiDock::Group g3{.name = "g3",
                           .active = "p3",
                           .left = 0,
                           .top = 0.5,
                           .right = 0.5,
                           .bottom = 1,
                           .tabs = "segments",
                           .edge = "bottom",
                           .panels = {&p3, &p4}};
        RguiDock::Group g4{.name = "g4",
                           .active = "p5",
                           .left = 0.5,
                           .top = 0.5,
                           .right = 1,
                           .bottom = 1,
                           .tabs = "none",
                           .edge = "right",
                           .panels = {&p5}};

        RguiDock::Dock dock;
        dock.setGroups({&g1, &g2, &g3, &g4});
        TestHost host{doc};
        host.attachStylesheet(dock.stylesheet());
        dock.mount(*content, host);
        doc->Show();
        dock.update(0.016f);
        ctx->Update();

        CHECK(doc->QuerySelector(".dock-tabs-standard.dock-edge-top") != nullptr);
        CHECK(doc->QuerySelector(".dock-tabs-icons.dock-edge-left .dock-tab-badge") != nullptr);
        CHECK(doc->QuerySelector(".dock-tabs-segments.dock-edge-bottom") != nullptr);
        CHECK(doc->QuerySelector(".dock-tabs-none.dock-edge-right") != nullptr);
        CHECK(doc->QuerySelector(".dock-corner") != nullptr);

        p1.id = 1;
        RguiDock::Panel* transferred = nullptr;
        dock.transfer = [&](RguiDock::Panel& panel) { transferred = &panel; };
        g1.tabs = "title";
        dock.update(0.016f);
        auto* tab = doc->QuerySelector(".dock-edge-top .dock-title");
        REQUIRE(tab != nullptr);
        tab->DispatchEvent(Rml::EventId::Mouseup, {{"button", Rml::Variant(1)}});
        REQUIRE(bool(host.menuAction));
        host.menuAction();
        CHECK(transferred == nullptr);
        dock.update(0.016f);
        CHECK(transferred == &p1);
        CHECK(doc->QuerySelector(".dock-edge-top .dock-placeholder") == nullptr);

        // Switch a group to "title" mode and verify rebuild + RAII EventScope survive SetInnerRML("").
        g4.tabs = "title";
        dock.update(0.016f);
        CHECK(doc->QuerySelector(".dock-tabs-title .dock-title") != nullptr);
        content->SetInnerRML("");
        dock.unmount();

        // Standalone EventScope RAII cleanup on destroyed element.
        Rml::ElementPtr orphan = doc->CreateElement("div");
        Rml::Element* rawOrphan = content->AppendChild(std::move(orphan));
        int hits = 0;
        Rgui::EventScope scope;
        scope.on(rawOrphan, Rml::EventId::Click, [&](Rml::Event&) { ++hits; });
        content->SetInnerRML("");
        scope.clear();
        CHECK(hits == 0);

        doc->Close();
        Rml::RemoveContext("dock-modes-test");
    }
    CHECK(Wgpu::errorCount() == initialErrors);
    CHECK(device.resources().size() == initialResources);
}

TEST(RguiDock_UnlinkedTouchingGroupsShareOneSplitterAndDragTogether, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    Rgui::WgpuRenderer renderer(device);
    Rgui::RmlSession session(&renderer);
    constexpr int W = 1000, H = 500;
    Rml::Context* ctx = Rml::CreateContext("dock-unlinked-shared-test", Rml::Vector2i(W, H));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rml::Element* content = doc->GetElementById("rgui-content");
    REQUIRE(content != nullptr);

    Lattice::Context lctx;
    const Lattice::NodeId rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "root");
    RguiDock::Group *nav = nullptr, *work = nullptr, *act = nullptr;
    RguiDock::Dock* dockPtr = nullptr;

    {
        Lattice::NodeBuild root{rootId, lctx.nodes};
        auto mkGrp = [&](std::string_view name, double l, double t, double r, double b) {
            auto g = root.emplace<RguiDock::Group>(name);
            g->name = std::string(name);
            g->left = l;
            g->top = t;
            g->right = r;
            g->bottom = b;
            g->nodePath = "/" + std::string(name);
            g.param("left", &RguiDock::Group::left).range(0.0, 1.0);
            g.param("top", &RguiDock::Group::top).range(0.0, 1.0);
            g.param("right", &RguiDock::Group::right).range(0.0, 1.0);
            g.param("bottom", &RguiDock::Group::bottom).range(0.0, 1.0);
            auto ex = root.exports();
            for (int s = 0; s < 4; ++s) g->sideExports[s] = ex.find(g.id(), RguiDock::GroupSides[s]);
            return g;
        };
        // Three touching groups with NO explicit &-links (same layout as user/rgui.yaml).
        nav = mkGrp("nav", 0.0, 0.0, 0.22, 1.0).get();
        work = mkGrp("work", 0.22, 0.0, 1.0, 0.72).get();
        act = mkGrp("act", 0.22, 0.72, 1.0, 1.0).get();
        dockPtr = root.construct<RguiDock::Dock, Rgui::ViewAPI>(root.exports()).get();
    }
    RguiDock::PlaceholderView v1("Nav"), v2("Work"), v3("Act");
    RguiDock::Panel p1{.name = "a", .title = "Nav", .view = &v1};
    RguiDock::Panel p2{.name = "b", .title = "Work", .view = &v2};
    RguiDock::Panel p3{.name = "c", .title = "Act", .view = &v3};
    nav->panels = {&p1};
    work->panels = {&p2};
    act->panels = {&p3};

    dockPtr->setGroups({nav, work, act});
    TestHost host{doc};
    host.attachStylesheet(dockPtr->stylesheet());
    dockPtr->mount(*content, host);
    doc->Show();
    dockPtr->update(0.016f);
    ctx->Update();

    // Must produce exactly 1 vertical splitter at x=0.22 (and 1 horizontal at y=0.72), NOT duplicate overlapping ones.
    Rml::ElementList vSplitters;
    doc->GetElementsByClassName(vSplitters, "dock-splitter-v");
    CHECK(vSplitters.size() == 1);

    // Drag the shared vertical seam from x=220 (0.22) right to x=360 (0.36): all 3 touching sides must move together!
    ctx->ProcessMouseMove(220, H / 2, 0);
    ctx->ProcessMouseButtonDown(0, 0);
    ctx->ProcessMouseMove(360, H / 2, 0);
    ctx->ProcessMouseButtonUp(0, 0);
    ctx->Update();

    CHECK(std::abs(nav->right - 0.36) < 0.005);
    CHECK(std::abs(work->left - 0.36) < 0.005);
    CHECK(std::abs(act->left - 0.36) < 0.005);

    dockPtr->unmount();
    doc->Close();
    Rml::RemoveContext("dock-unlinked-shared-test");
    lctx.nodes.ops.destroyBranch(rootId);
}

TEST(RguiDock_ComposedSideSetterClampsToNeighbors, Lattice::Fixture) {
    DLLoader libraries;
    Lattice::Context lctx;
    Lattice::PackageManager packages{lctx.nodes, libraries};
    const std::filesystem::path appRoot{LAB_ROOT};
    packages.scanDirectory(appRoot / "packages/nodes");
    packages.scanDirectory(appRoot / "packages/rgui");
    packages.scanDirectory(appRoot / "packages/rgui-dock");
    packages.checkCandidates();
    REQUIRE(packages.loadCandidates() == 3);

    const Lattice::NodeId rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "root");
    const auto dockBp = lctx.blueprints.resolve("Rgui-dock::Dock");
    const auto grpBp = lctx.blueprints.resolve("Rgui-dock::Group");

    const auto dockId = lctx.nodes.builder.add(rootId, dockBp, "dock");
    const auto navId = lctx.nodes.builder.add(dockId, grpBp, "navigation");
    const auto wsId = lctx.nodes.builder.add(dockId, grpBp, "workspace");
    lctx.nodes.ops.maintain();

    Lattice::ExportsView ex{lctx.nodes};
    auto setVal = [&](Lattice::NodeId n, std::string_view p, double v) {
        REQUIRE(ex.set(ex.resolveExport(ex.find(n, p)), Lattice::Value{v}).ok());
    };
    REQUIRE(ex.link(ex.find(wsId, "left"), "/dock/navigation/right").ok());
    setVal(navId, "right", 0.22);
    setVal(wsId, "right", 0.76);

    // Pushing navigation/right past workspace/right - 0.08 must clamp to 0.68; below +0.08 must clamp to 0.08.
    setVal(navId, "right", 0.95);
    CHECK(std::abs(ex.value(ex.find(navId, "right")).value().get<double>() - 0.68) < 1e-6);
    CHECK(std::abs(ex.value(ex.find(wsId, "left")).value().get<double>() - 0.68) < 1e-6);

    setVal(navId, "right", 0.01);
    CHECK(std::abs(ex.value(ex.find(navId, "right")).value().get<double>() - 0.08) < 1e-6);

    lctx.nodes.ops.destroyBranch(rootId);
}
