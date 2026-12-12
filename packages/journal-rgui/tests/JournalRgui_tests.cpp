#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <RmlUi/Core.h>
#include <journal-rgui/JournalPanel.hpp>
#include <lattice-test/Tests.hpp>
#include <rgui/RmlRuntime.hpp>

namespace {
struct MockJournal {
    int64_t totalCount = 1;
    int64_t unreadCount = 1;
};
} // namespace

TEST(JournalRgui_DisplaysEntriesFromJournalExports, Lattice::Fixture) {
    Lattice::Context runtime;
    auto& sys = runtime.nodes;
    const auto root = sys.factory.folder(Lattice::InvalidNodeId, "Root");
    sys.blueprints.addComposition("Journal", [](NodeBuild n) {
        auto j = n.construct<MockJournal>();
        j.param("totalCount", &MockJournal::totalCount);
        j.param("unreadCount", &MockJournal::unreadCount);
        j.action<std::optional<int64_t>>("recent",
                                         [](MockJournal&, Lattice::ActionContext& ctx, std::optional<int64_t>) {
                                             Lattice::Object e;
                                             e.emplace("time", Lattice::Value{std::string("12:00:00")});
                                             e.emplace("level", Lattice::Value{std::string("info")});
                                             e.emplace("source", Lattice::Value{std::string("Runtime")});
                                             e.emplace("text", Lattice::Value{std::string("Boot finished")});
                                             Lattice::Array rows;
                                             rows.push_back(Lattice::Value{std::move(e)});
                                             ctx.emit(Lattice::Value{std::move(rows)});
                                         },
                                         {"limit"});
        j.action("markRead", [](MockJournal& self) { self.unreadCount = 0; });
        j.action("clear", [](MockJournal& self) { self.totalCount = 0; });
    });
    sys.builder.add(root, sys.blueprints.resolve("Journal"), "");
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
    Rml::Context* ctx = Rml::CreateContext("journal-rgui-test", Rml::Vector2i(640, 240));
    REQUIRE(ctx != nullptr);
    Rml::ElementDocument* doc = ctx->LoadDocumentFromMemory(
        "<rml><head><style>body,div{display:block;}</style></head><body><div id='slot'></div></body></rml>");
    REQUIRE(doc != nullptr);
    doc->Show();

    Lattice::TreeView tree(sys);
    ExportsView exports(sys);
    Rgui::PanelHost host;
    JournalRgui::JournalPanel panel(tree, exports, root);
    panel.mount(*doc->GetElementById("slot"), host);
    CHECK(doc->GetElementById("slot")->QuerySelector(".jrn-row") != nullptr);
    panel.unmount();

    doc->Close();
    Rml::RemoveContext("journal-rgui-test");
}
