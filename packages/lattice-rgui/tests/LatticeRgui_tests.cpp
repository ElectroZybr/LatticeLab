#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <RmlUi/Core.h>
#include <lattice-rgui/Panels.hpp>
#include <lattice-test/Tests.hpp>
#include <rgui/RmlRuntime.hpp>

namespace {
struct MockRgui { std::string selected; };
struct MockSim {
    bool running = false;
    double dt = 0.01;
    std::string mode = "fast";
    int steps = 0;
    void step() { ++steps; }
};
} // namespace

TEST(LatticeRgui_TreeAndInspectorSelectEditAndInvoke, Lattice::Fixture) {
    Lattice::Context runtime;
    auto& sys = runtime.nodes;
    const auto root = sys.factory.folder(Lattice::InvalidNodeId, "Root");
    sys.blueprints.addComposition("Rgui", [](NodeBuild n) {
        auto r = n.construct<MockRgui>();
        r.param("selected", &MockRgui::selected);
    });
    sys.blueprints.addComposition("Sim", [](NodeBuild n) {
        auto s = n.construct<MockSim>();
        s.param("running", &MockSim::running);
        s.param("dt", &MockSim::dt);
        s.param("mode", &MockSim::mode).choices({"fast", "accurate"});
        s.action("step", &MockSim::step);
    });
    const auto rguiId = sys.builder.add(root, sys.blueprints.resolve("Rgui"), "");
    const auto simId = sys.builder.add(root, sys.blueprints.resolve("Sim"), "Sim");
    sys.ops.maintain();

    struct NullRender final : Rml::RenderInterface {
        Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override {
            return 1;
        }
        void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
        void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
        void EnableScissorRegion(bool) override {}
        void SetScissorRegion(Rml::Rectanglei) override {}
        Rml::TextureHandle LoadTexture(Rml::Vector2i&, const Rml::String&) override { return 1; }
        Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
        void ReleaseTexture(Rml::TextureHandle) override {}
    };
    NullRender render;
    Rgui::RmlSession session(&render);
    Rml::Context* ctx = Rml::CreateContext("lattice-rgui-test", Rml::Vector2i(640, 480));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc =
        ctx->LoadDocumentFromMemory("<rml><head><style>body,div{display:block;}</style></head>"
                                    "<body><div id='tree'></div><div id='insp'></div></body></rml>");
    REQUIRE(doc != nullptr);
    doc->Show();

    Lattice::TreeView tree(sys);
    ExportsView exports(sys);
    Rgui::PanelHost host;
    LatticeRgui::TreePanel treePanel(tree, exports, root);
    LatticeRgui::InspectorPanel inspPanel(tree, exports, root);

    treePanel.mount(*doc->GetElementById("tree"), host);
    inspPanel.mount(*doc->GetElementById("insp"), host);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-row") != nullptr);

    // Select Sim node via /Rgui/selected and verify Inspector renders its params & actions.
    const auto selId = exports.find(rguiId, "selected");
    REQUIRE(selId != Lattice::InvalidExportId);
    (void)exports.set(exports.resolveExport(selId), Lattice::Value{tree.path(simId)});
    inspPanel.update(0.2f);
    CHECK(doc->GetElementById("insp")->QuerySelector(".rgui-param-row") != nullptr);
    auto* actBtn = doc->GetElementById("insp")->QuerySelector(".rgui-action-btn");
    REQUIRE(actBtn != nullptr);
    actBtn->DispatchEvent(Rml::EventId::Click, {});
    CHECK(static_cast<MockSim*>(sys.registry.require(simId).object.ptr)->steps == 1);

    treePanel.unmount();
    inspPanel.unmount();
    doc->Close();
    Rml::RemoveContext("lattice-rgui-test");
}
