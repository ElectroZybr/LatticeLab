#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/FileExports.hpp>
#include <RmlUi/Core.h>
#include <lattice-rgui/Panels.hpp>
#include <lattice-test/Tests.hpp>
#include <lattice-tools/FileSet.hpp>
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
    sys.blueprints.addComposition("Rgui", [](Lattice::NodeBuild n) {
        auto r = n.construct<MockRgui>();
        r.param("selected", &MockRgui::selected);
    });
    sys.blueprints.addComposition("Sim", [](Lattice::NodeBuild n) {
        auto s = n.construct<MockSim>();
        s.param("running", &MockSim::running);
        s.param("dt", &MockSim::dt);
        s.param("mode", &MockSim::mode).choices({"fast", "accurate"});
        s.action("step", &MockSim::step);
    });
    const auto rguiId = sys.builder.add(root, sys.blueprints.resolve("Rgui"), "");
    const auto simId = sys.builder.add(root, sys.blueprints.resolve("Sim"), "Sim");
    (void)sys.factory.folder(simId, "Leaf");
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
    Lattice::ExportsView exports(sys);
    Rgui::PanelHost host;
    LatticeRgui::TreePanel treePanel(tree, exports, root);
    LatticeRgui::InspectorPanel inspPanel(tree, exports, root);

    treePanel.mount(*doc->GetElementById("tree"), host);
    inspPanel.mount(*doc->GetElementById("insp"), host);
    auto* firstTreeRow = doc->GetElementById("tree")->QuerySelector(".lt-tree-row");
    CHECK(firstTreeRow != nullptr);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-guide .lt-g-h") != nullptr);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-guide .lt-g-v.last") != nullptr);
    treePanel.update(0.3f);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-row") == firstTreeRow);

    // Select Sim node via /Rgui/selected and verify Tree + Inspector update synchronously on the same frame (dt=0).
    const auto selId = exports.find(rguiId, "selected");
    REQUIRE(selId != Lattice::InvalidExportId);
    (void)exports.set(exports.resolveExport(selId), Lattice::Value{tree.path(simId)});
    treePanel.update(0.0f);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-row") == firstTreeRow);
    CHECK(doc->GetElementById("tree")->QuerySelector(".lt-tree-row.selected") != nullptr);
    inspPanel.update(0.0f);
    CHECK(doc->GetElementById("insp")->QuerySelector(".rgui-param-row") != nullptr);
    auto* actBtn = doc->GetElementById("insp")->QuerySelector(".rgui-action-btn");
    REQUIRE(actBtn != nullptr);
    actBtn->DispatchEvent(Rml::EventId::Click, {});
    CHECK(static_cast<MockSim*>(sys.registry.require(simId).object.ptr)->steps == 1);

    treePanel.unmount();
    inspPanel.unmount();

    // Verify PackagesPanel stages toggles without mutating /Packages until Apply, then applies in order.
    auto pkgsSet = Lattice::NodeBuild{root, sys}.emplace<Lattice::FileSet>(
        "Packages", std::vector<std::string>{".so"},
        [](const std::filesystem::path&, bool) { return Lattice::ParamResult{}; }, false);
    Lattice::exportFileSet(pkgsSet);
    pkgsSet->setSources({{"Alpha", "/pkg/libAlpha.so"}});
    sys.ops.maintain();

    LatticeRgui::PackagesPanel pkgsPanel(tree, exports, root);
    pkgsPanel.mount(*doc->GetElementById("tree"), host);
    auto* pkgRow = doc->GetElementById("tree")->QuerySelector(".lt-pkg-row");
    REQUIRE(pkgRow != nullptr);
    auto* sw = pkgRow->QuerySelector(".rgui-switch");
    REQUIRE(sw != nullptr);
    sw->DispatchEvent(Rml::EventId::Click, {});
    CHECK(!pkgsSet->entries().at("Alpha").enabled); // Staged only, not committed yet.
    auto* applyBtn = doc->GetElementById("tree")->QuerySelector(".lt-pkg-bar .rgui-btn");
    REQUIRE(applyBtn != nullptr);
    applyBtn->DispatchEvent(Rml::EventId::Click, {});
    CHECK(pkgsSet->entries().at("Alpha").enabled);
    pkgsPanel.unmount();

    doc->Close();
    Rml::RemoveContext("lattice-rgui-test");
}
