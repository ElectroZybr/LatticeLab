#include <RmlUi/Core.h>
#include <exception>
#include <graphics-rgui/SceneView.hpp>
#include <graphics/Scene.hpp>
#include <graphics/Viewport.hpp>
#include <graphics/objects/Camera.hpp>
#include <lattice-test/Tests.hpp>
#include <memory>
#include <rgui/Runtime.hpp>
#include <wgpu/Device.hpp>

TEST(GraphicsRgui_SceneViewZeroCopyRenderAndCleanup, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> devicePtr;
    try {
        devicePtr = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& error) { SKIP(error.what()); }
    auto& device = *devicePtr;
    const uint64_t initialErrors = Wgpu::errorCount();
    const size_t initialResources = device.resources().size();

    {
        Rgui::Runtime runtime(device);
        Scene scene(device);
        Camera camera;
        Viewport viewport(scene);
        viewport.setCamera(&camera);

        Rml::Context* ctx = Rml::CreateContext("graphics-rgui-test", Rml::Vector2i(320, 200));
        REQUIRE(ctx != nullptr);
        Rml::ElementDocument* doc = ctx->LoadDocumentFromMemory(
            "<rml><head><style>body,div{display:block;width:320px;height:200px;margin:0;}</style></head>"
            "<body><div id='slot'></div></body></rml>");
        REQUIRE(doc != nullptr);
        doc->Show();
        ctx->Update();

        Rgui::PanelHost host;
        GraphicsRgui::SceneView view(device, viewport, runtime, Lattice::Focus<InputTargetAPI>{});
        view.mount(*doc->GetElementById("slot"), host);
        CHECK(view.needsRedraw());
        view.update(0.016f);
        CHECK(view.renderedFrames() == 1);
        CHECK(view.textureHandle() != 0);
        view.unmount();
        CHECK(view.textureHandle() == 0);

        doc->Close();
        Rml::RemoveContext("graphics-rgui-test");
    }

    CHECK(Wgpu::errorCount() == initialErrors);
    CHECK(device.resources().size() == initialResources);
}
