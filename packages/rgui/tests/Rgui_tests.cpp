#include <RmlUi/Core.h>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <array>
#include <lattice-test/Tests.hpp>
#include <memory>
#include <rgui/ViewAPI.hpp>
#include <rgui/InputMap.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ThemeStyle.hpp>
#include <rgui/WelcomeView.hpp>
#include <rgui/WgpuRenderer.hpp>
#include <rgui/shell/Shell.hpp>
#include <rgui/ui/controls/Controls.hpp>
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

std::unique_ptr<Wgpu::Device> tryCreateDevice(Wgpu::Instance& instance) {
    try {
        return std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    return nullptr;
}

} // namespace

TEST(Rgui_RendersDocumentToOffscreenTextureCleanly, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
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
        const auto docPath = Rgui::RmlSession::resolveConfig("window.html");
        Rml::ElementDocument* doc = ctx->LoadDocument(docPath.string());
        REQUIRE(doc != nullptr);
        Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
        Rml::Element* content = doc->GetElementById("rgui-content");
        REQUIRE(content != nullptr);

        Rgui::PanelHost host;
        Rgui::WelcomeView welcome;
        Rgui::attachStylesheet(*content, welcome.stylesheet());
        welcome.mount(*content, host);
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

TEST(Rgui_Gate1RepresentativeFrameScreenshot, Lattice::Fixture) {
    Wgpu::Instance instance;
    auto devicePtr = tryCreateDevice(instance);
    auto& device = *devicePtr;
    const uint64_t initialErrors = Wgpu::errorCount();
    const size_t initialResources = device.resources().size();

    constexpr int width = 960;
    constexpr int height = 540;
    const char* envOut = std::getenv("RGUI_GATE1_SHOT");
    const std::filesystem::path outPath =
        (envOut && *envOut) ? std::filesystem::path(envOut)
                            : (std::filesystem::current_path() / "build" / "test_tmp" / "gate1_shot.png");

    {
        Rgui::WgpuRenderer renderer(device);
        Rgui::RmlSession session(&renderer);
        Rgui::IconCatalog icons;
        renderer.setIconResolver([&](std::string_view name) -> std::optional<std::string> {
            auto src = icons.sourceFor(name);
            return src.empty() ? std::nullopt : std::optional{std::move(src)};
        });

        Lattice::Context lctx;
        const auto rootId = lctx.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
        Lattice::NodeBuild root{rootId, lctx.nodes};
        bool enabled = true;
        std::string mode = "Standard";
        double value = 42.0;
        std::string color = "#42b883 bold";
        root.param("enabled", enabled);
        root.param("mode", mode).choices({"Standard", "Compact", "Custom"});
        root.param("value", value).range(0.0, 100.0);
        root.param("color", color);
        root.action("save", [] {});
        root.action("settings", [] {});

        auto bar = root.branch("bar");
        auto leftZone = bar.branch("left");
        leftZone.allowAliases();
        auto fileMenu = leftZone.branch("File");
        fileMenu.allowAliases();
        (void)root.exports().addAlias(fileMenu.id(), "save", "/save");
        (void)root.exports().addAlias(fileMenu.id(), "settings", "/settings");

        Rml::Context* ctx = Rml::CreateContext("gate1-shot", Rml::Vector2i(width, height));
        REQUIRE(ctx != nullptr);
        Rml::ElementDocument* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
        REQUIRE(doc != nullptr);

        Rgui::ThemeSync theme;
        const auto sheets = theme.buildSheetList(std::array<std::filesystem::path, 2>{
            Rgui::RmlSession::resolveConfig("shell.css"), Rgui::Ui::controlsStylesheet()});
        if (auto sheet = theme.sharedStylesheet(sheets)) doc->SetStyleSheetContainer(std::move(sheet));

        if (auto* hdr = doc->GetElementById("rgui-header")) hdr->SetClass("hidden", false);
        Rgui::PanelHost host;
        Rgui::MenuRenderer menu({.exports = root.exports(), .tree = root.tree(), .icons = &icons}, host);
        if (auto* hdrLeft = doc->GetElementById("rgui-header-left")) menu.mountBar(*hdrLeft, bar.id());

        Rgui::Ui::EventScope scope;
        if (auto* content = doc->GetElementById("rgui-content")) {
            content->SetInnerRML(
                "<div style='display:flex;flex-direction:row;gap:12dp;padding:12dp;width:100%;height:100%;'>"
                "<div id='nav' style='width:220dp;background-color:#1b1b1f;border:1dp #2f333a;border-radius:5dp;"
                "padding:10dp;display:flex;flex-direction:column;gap:8dp;'>"
                "<div style='font-size:15dp;'>Навигация</div>"
                "<div id='nav-icons' style='display:flex;flex-direction:row;gap:8dp;align-items:center;'></div>"
                "</div>"
                "<div id='panel' style='flex:1;background-color:#1b1b1f;border:1dp #2f333a;border-radius:5dp;"
                "padding:12dp;display:flex;flex-direction:column;gap:10dp;'>"
                "<div style='font-size:16dp;'>Контролы Rgui.ui — Привет, LatticeLab!</div>"
                "<div id='ctrl-box' style='display:flex;flex-direction:column;gap:8dp;'></div>"
                "</div></div>");
            if (auto* navIcons = doc->GetElementById("nav-icons")) {
                Rgui::Ui::Icon(*navIcons, "icon://save");
                Rgui::Ui::Icon(*navIcons, "icon://settings");
                Rgui::Ui::Icon(*navIcons, "icon://folder");
            }
            if (auto* box = doc->GetElementById("ctrl-box")) {
                Rgui::Ui::Button(*box, scope, "Сохранить", [] {}, Rgui::Ui::ButtonStyle{}, "icon://save");
                auto sw = Rgui::Ui::Switch(*box, scope, {}, root.exports(), root.exports().find(rootId, "enabled"));
                auto cb = Rgui::Ui::Checkbox(*box, scope, "Активный режим", {}, root.exports(),
                                             root.exports().find(rootId, "enabled"));
                auto seg = Rgui::Ui::SegmentedControl(*box, scope, {}, {}, root.exports(),
                                                      root.exports().find(rootId, "mode"));
                auto sl = Rgui::Ui::NumberSlider(*box, scope, {.min = 0.0, .max = 100.0, .step = 1.0}, {},
                                                 root.exports(), root.exports().find(rootId, "value"));
                if (sl.element()) sl.element()->SetProperty("width", "260dp");
                auto cp = Rgui::Ui::ColorPicker(*box, scope, {}, root.exports(), root.exports().find(rootId, "color"));
                (void)sw;
                (void)cb;
                (void)seg;
                (void)cp;
            }
        }

        Rgui::FloatingPanel floating;
        floating.open(*doc, "gate1", "Уведомления", "bottom-right");
        if (auto* fl = floating.element()) {
            Rml::ElementList bodies;
            fl->GetElementsByClassName(bodies, "rgui-floating-body");
            if (!bodies.empty()) bodies[0]->SetInnerRML("<div>Волна 1: RmlUi + WebGPU готов!</div>");
        }

        doc->Show();
        ctx->Update();
        renderer.captureToFile(*ctx, outPath, {}, theme.tokens().clearColor);
        CHECK(std::filesystem::exists(outPath));
        CHECK(std::filesystem::file_size(outPath) > 512);

        floating.close();
        menu.unmount();
        scope.clear();
        doc->Close();
        Rml::RemoveContext("gate1-shot");
        lctx.nodes.ops.destroyBranch(rootId);
    }

    CHECK(Wgpu::errorCount() == initialErrors);
    CHECK(device.resources().size() == initialResources);
    if (!envOut || !*envOut) {
        std::error_code ec;
        std::filesystem::remove(outPath, ec);
    }
}
