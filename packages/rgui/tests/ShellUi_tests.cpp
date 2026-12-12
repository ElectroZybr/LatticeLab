#include <RmlUi/Core.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/TableExports.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <rgui/RmlRuntime.hpp>
#include <rgui/ThemeStyle.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui/shell/Shell.hpp>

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

void writeText(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::trunc);
    out << text;
}

class MockDocIO final : public Lattice::DocumentIO {
public:
    bool supports(const std::filesystem::path& p) const override { return p.extension() == ".toml"; }
    void write(const std::filesystem::path&, const Lattice::Document&) const override {}
    Lattice::Document read(const std::filesystem::path& p) const override {
        std::ifstream in(p);
        Lattice::Object root;
        std::string sec;
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || line[0] == '#') continue;
            if (line.front() == '[' && line.back() == ']') {
                sec = line.substr(1, line.size() - 2);
                if (!root.contains(sec)) root[sec] = Lattice::Value{Lattice::Object{}};
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos || sec.empty()) continue;
            auto trim = [](std::string s) {
                while (!s.empty() && (s.front() == ' ' || s.front() == '"')) s.erase(s.begin());
                while (!s.empty() && (s.back() == ' ' || s.back() == '"' || s.back() == '\r')) s.pop_back();
                return s;
            };
            const std::string key = trim(line.substr(0, eq));
            const std::string val = trim(line.substr(eq + 1));
            auto obj = root[sec].get<Lattice::ObjectPtr>();
            if (const auto dot = key.find('.'); dot != std::string::npos) {
                const auto subKey = key.substr(0, dot), leaf = key.substr(dot + 1);
                if (!obj->contains(subKey)) (*obj)[subKey] = Lattice::Value{Lattice::Object{}};
                (*(*obj)[subKey].get<Lattice::ObjectPtr>())[leaf] = Lattice::Value{val};
            } else
                (*obj)[key] = Lattice::Value{val};
        }
        return Lattice::Document(std::move(root));
    }
};

class NullRender final : public Rml::RenderInterface {
public:
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override {
        return 1;
    }
    void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
    void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
    Rml::TextureHandle LoadTexture(Rml::Vector2i& dim, const Rml::String&) override {
        dim = {16, 16};
        return 1;
    }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
    void ReleaseTexture(Rml::TextureHandle) override {}
    void EnableScissorRegion(bool) override {}
    void SetScissorRegion(Rml::Rectanglei) override {}
    void SetTransform(const Rml::Matrix4f*) override {}
};

class BindsTable final : public Lattice::Table {
public:
    std::vector<std::string> verbs{"save", "quit"};
    std::vector<std::string> triggers{"Mod+KeyS", "Mod+KeyQ"};
    size_t rows() const noexcept override { return verbs.size(); }
    size_t columns() const noexcept override { return 2; }
    Lattice::ColumnView column(size_t i) const override {
        return i == 0 ? Lattice::ColumnView{"verb", Lattice::tableType<std::string>(), verbs.data(), verbs.size(),
                                            sizeof(std::string)}
                      : Lattice::ColumnView{"triggers", Lattice::tableType<std::string>(), triggers.data(),
                                            triggers.size(), sizeof(std::string)};
    }
    void resize(size_t n) override {
        verbs.resize(n);
        triggers.resize(n);
    }

protected:
    void* mutableElement(size_t c, size_t r) override { return c == 0 ? &verbs[r] : &triggers[r]; }
};

class StubView final : public Rgui::FloatingViewAPI {
public:
    bool mounted = false, isVisible = true;
    int updates = 0;
    std::string_view anchor() const override { return "bottom-right"; }
    bool visible() const override { return isVisible; }
    void mount(Rml::Element& c, Rgui::PanelHost&) override {
        mounted = true;
        c.SetInnerRML("<span>widget</span>");
    }
    void unmount() override { mounted = false; }
    void update(float) override { ++updates; }
};

void clickEl(Rml::Element* el) {
    REQUIRE(el != nullptr);
    Rml::Dictionary p;
    p["button"] = 0;
    el->DispatchEvent(Rml::EventId::Click, p);
}

} // namespace

TEST(ShellUi_LocaleCatalogLayeredFallbackAndCycles, Lattice::Fixture) {
    TempDir tmp("locales");
    writeText(tmp.path / "pkgA" / "en" / "shell.toml",
              "[messages]\n\"menu.file\" = \"PkgFile\"\n\"nested.ok\" = \"OK\"\n");
    writeText(tmp.path / "base" / "en" / "meta.toml", "[messages]\nsave = \"Save\"\n");
    writeText(tmp.path / "base" / "en" / "shell.toml", "[messages]\n\"menu.file\" = \"File\"\n");
    writeText(tmp.path / "user" / "en" / "shell.toml", "[messages]\n\"menu.file\" = \"UserFile\"\n");
    writeText(tmp.path / "base" / "ru" / "meta.toml", "[meta]\nfallback = \"en\"\n[messages]\nsave = \"Сохранить\"\n");
    writeText(tmp.path / "base" / "uk" / "meta.toml", "[meta]\nfallback = \"ru\"\n");
    writeText(tmp.path / "base" / "cycA" / "meta.toml", "[meta]\nfallback = \"cycB\"\n");
    writeText(tmp.path / "base" / "cycB" / "meta.toml", "[meta]\nfallback = \"cycA\"\n");

    MockDocIO io;
    Rgui::LocaleCatalog cat(&io, "en", {{tmp.path / "pkgA", "pkgA"}, {tmp.path / "base", ""}, {tmp.path / "user", ""}});
    CHECK(cat.current() == "en");
    CHECK(cat.revision() == 1);
    CHECK(cat.tr("save") == "Save");
    CHECK(cat.tr("shell.menu.file") == "UserFile");
    CHECK(cat.tr("pkgA.shell.nested.ok") == "OK");

    CHECK(!cat.select("missing").ok());
    REQUIRE(cat.select("uk").ok(), "select uk succeeds");
    CHECK(cat.tr("save") == "Сохранить");
    CHECK(cat.tr("shell.menu.file") == "UserFile");

    REQUIRE(cat.select("cycA").ok(), "select cycA succeeds");
    CHECK(cat.tr("save") == "Save"); // cycle broken, falls back to default "en"
    CHECK(cat.tr("unknown.key", "Fallback") == "Fallback");
    cat.reload();
    CHECK(cat.revision() == 4);
}

TEST(ShellUi_IconCatalogBuiltinAndLayeredOverrides, Lattice::Fixture) {
    TempDir tmp("icons");
    writeText(tmp.path / "layer1" / "close.svg", "<svg/>");
    writeText(tmp.path / "layer1" / "badge.color.svg", "<svg/>");
    writeText(tmp.path / "layer2" / "close.png", "png");

    Rgui::IconCatalog icons({tmp.path / "layer1", tmp.path / "layer2"});
    for (std::string_view name :
         {"close", "minimize", "maximize", "restore", "menu", "chevron-left", "chevron-right", "chevron-down", "check",
          "folder", "file", "search", "settings", "undo", "redo", "reset", "pin", "minus", "save"}) {
        CHECK(icons.find(name).has_value());
        CHECK(!icons.sourceFor(name).empty());
    }
    CHECK(icons.sourceFor("save").starts_with("svg:<svg"));
    const auto overridden = icons.find("close");
    REQUIRE(overridden.has_value());
    CHECK(overridden->color);
    CHECK(icons.sourceFor("close") == (tmp.path / "layer2" / "close.png").generic_string());
    CHECK(icons.find("badge")->color);
    const auto rev = icons.revision();
    icons.reload();
    CHECK(icons.revision() == rev + 1);
}

TEST(ShellUi_ExportGroupMenuRendererAndBrokenAliases, Lattice::Fixture) {
    NullRender render;
    Rgui::RmlSession session(&render);
    Rml::Context* ctx = Rml::CreateContext("shell_menu_test", Rml::Vector2i(800, 600));
    REQUIRE(ctx != nullptr);
    auto* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("shell.css"));
    doc->Show();

    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto actionsId = runtime.nodes.factory.folder(rootId, "Actions");
    const auto bindsId = runtime.nodes.factory.folder(actionsId, "binds");
    const auto appId = runtime.nodes.factory.folder(rootId, "App");
    const auto barId = runtime.nodes.factory.folder(rootId, "bar");
    const auto leftId = runtime.nodes.factory.folder(barId, "left");
    const auto fileId = runtime.nodes.factory.folder(leftId, "file");
    const auto centerId = runtime.nodes.factory.folder(barId, "center");
    const auto widgetId = runtime.nodes.factory.folder(centerId, "search");
    const auto rightId = runtime.nodes.factory.folder(barId, "right");

    int saveCount = 0;
    bool autosave = false;
    std::string mode = "fast";
    int64_t steps = 2;
    StubView widgetView;
    Rgui::PanelHost host;
    Rgui::IconCatalog icons;
    MockDocIO io;
    Rgui::LocaleCatalog locales(&io, "en", {});

    {
        auto bindsTbl = std::make_shared<BindsTable>();
        ::NodeBuild bindsBuild{bindsId, runtime.nodes};
        bindsBuild.action("view", [bindsTbl](Lattice::ActionContext& c) { c.present<Lattice::Table>(*bindsTbl); });

        ::NodeBuild appBuild{appId, runtime.nodes};
        appBuild.action("save", [&] { ++saveCount; });
        appBuild.param("autosave", autosave);
        appBuild.param("mode", mode).choices({"fast", "accurate"});
        appBuild.param("steps", steps).range(1, 10);

        ::NodeBuild barBuild{barId, runtime.nodes};
        barBuild.allowAliases();
        ::NodeBuild leftBuild{leftId, runtime.nodes};
        leftBuild.allowAliases();
        ::NodeBuild fileBuild{fileId, runtime.nodes};
        fileBuild.allowAliases();
        REQUIRE(fileBuild.addAlias("save", "/App/save").ok());
        CHECK(!fileBuild.addAlias("broken", "/Missing/export").ok());
        REQUIRE(fileBuild.addAlias("autosave", "/App/autosave").ok());
        REQUIRE(fileBuild.addAlias("mode", "/App/mode").ok());
        REQUIRE(fileBuild.addAlias("steps", "/App/steps").ok());
        ::NodeBuild rightBuild{rightId, runtime.nodes};
        rightBuild.allowAliases();
        REQUIRE(rightBuild.addAlias("save", "/App/save").ok());

        Rgui::ShellServices sv{
            .exports = appBuild.exports(),
            .tree = appBuild.tree(),
            .locales = &locales,
            .icons = &icons,
            .resolveView = [&](Lattice::NodeId id) -> Rgui::ViewAPI* { return id == widgetId ? &widgetView : nullptr; },
        };
        Rgui::MenuRenderer menu(sv, host);
        auto* header = doc->GetElementById("rgui-header");
        REQUIRE(header != nullptr);
        header->SetClass("hidden", false);
        menu.mountBar(*header, barId);
        CHECK(widgetView.mounted);
        menu.mountBar(*header, barId);
        CHECK(doc->GetElementById("rgui-header-left") != nullptr);
        CHECK(doc->GetElementById("rgui-header-center") != nullptr);
        CHECK(doc->GetElementById("rgui-header-right") != nullptr);
        CHECK(widgetView.mounted);

        Rml::ElementList triggers;
        doc->GetElementsByClassName(triggers, "rgui-bar-item");
        REQUIRE(!triggers.empty());
        clickEl(triggers[0]);
        CHECK(menu.isOpen());

        Rml::ElementList popups;
        doc->GetElementsByClassName(popups, "rgui-popup");
        REQUIRE(popups.size() == 1);
        Rml::ElementList rows;
        popups[0]->GetElementsByClassName(rows, "rgui-menu-row");
        REQUIRE(rows.size() == 5);
        CHECK(rows[1]->IsClassSet("disabled")); // broken alias did not throw and rendered disabled
        CHECK(popups[0]->GetInnerRML().find("Ctrl+S") != std::string::npos ||
              popups[0]->GetInnerRML().find("Cmd+S") != std::string::npos);

        clickEl(rows[0]); // save
        CHECK(saveCount == 1);
        CHECK(!menu.isOpen());

        clickEl(triggers[0]);
        popups.clear();
        doc->GetElementsByClassName(popups, "rgui-popup");
        rows.clear();
        popups[0]->GetElementsByClassName(rows, "rgui-menu-row");
        clickEl(rows[2]); // autosave bool toggle
        CHECK(autosave);

        // Numeric +/- buttons: cumulative updates + live .rgui-menu-shortcut text node refresh
        clickEl(triggers[0]);
        popups.clear();
        doc->GetElementsByClassName(popups, "rgui-popup");
        rows.clear();
        popups[0]->GetElementsByClassName(rows, "rgui-menu-row");
        Rml::ElementList stepBtns, stepVals;
        rows[4]->GetElementsByTagName(stepBtns, "button");
        rows[4]->GetElementsByClassName(stepVals, "rgui-menu-shortcut");
        REQUIRE(stepBtns.size() == 2);
        REQUIRE(stepVals.size() == 1);
        CHECK(stepVals[0]->GetInnerRML() == "2");
        clickEl(stepBtns[1]); // + -> 3
        CHECK(steps == 3);
        CHECK(stepVals[0]->GetInnerRML() == "3");
        clickEl(stepBtns[1]); // + -> 4 (cumulative, not stuck at 3)
        CHECK(steps == 4);
        CHECK(stepVals[0]->GetInnerRML() == "4");
        clickEl(stepBtns[0]); // - -> 3
        CHECK(steps == 3);
        CHECK(stepVals[0]->GetInnerRML() == "3");
        clickEl(stepBtns[0]); // - -> 2
        CHECK(steps == 2);
        CHECK(stepVals[0]->GetInnerRML() == "2");
        menu.closePopups(0);

        // Keyboard nav: open popup -> Down x3 to mode -> Right opens choices -> Down -> Enter picks "accurate"
        clickEl(triggers[0]);
        Rml::Dictionary kd;
        kd["key_identifier"] = Rml::Input::KI_DOWN;
        for (int i = 0; i < 3; ++i) doc->DispatchEvent(Rml::EventId::Keydown, kd);
        kd["key_identifier"] = Rml::Input::KI_RIGHT;
        doc->DispatchEvent(Rml::EventId::Keydown, kd);
        popups.clear();
        doc->GetElementsByClassName(popups, "rgui-popup");
        CHECK(popups.size() == 2);
        kd["key_identifier"] = Rml::Input::KI_DOWN;
        doc->DispatchEvent(Rml::EventId::Keydown, kd);
        doc->DispatchEvent(Rml::EventId::Keydown, kd);
        kd["key_identifier"] = Rml::Input::KI_RETURN;
        doc->DispatchEvent(Rml::EventId::Keydown, kd);
        CHECK(mode == "accurate");
        CHECK(!menu.isOpen());

        // ContextMenuItem span + clamping near bottom-right corner
        int customPicked = 0;
        std::vector<Rgui::ContextMenuItem> items{
            {.label = "Run", .shortcut = "F5", .onSelect = [&] { ++customPicked; }},
            {.separator = true},
            {.label = "Nope", .disabled = true},
        };
        menu.openContextMenu(*doc, {790.f, 590.f}, items);
        CHECK(menu.isOpen());
        popups.clear();
        doc->GetElementsByClassName(popups, "rgui-popup");
        ctx->Update();
        CHECK(popups[0]->GetAbsoluteLeft() + popups[0]->GetOffsetWidth() <= 800.f);
        CHECK(popups[0]->GetAbsoluteTop() + popups[0]->GetOffsetHeight() <= 600.f);
        rows.clear();
        popups[0]->GetElementsByClassName(rows, "rgui-menu-row");
        clickEl(rows[0]);
        CHECK(customPicked == 1);

        menu.unmount();
        CHECK(!widgetView.mounted);
    }
    doc->Close();
    Rml::RemoveContext("shell_menu_test");
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(ShellUi_FloatingPanelAnchorDragRememberResetAndDismiss, Lattice::Fixture) {
    NullRender render;
    Rgui::RmlSession session(&render);
    Rml::Context* ctx = Rml::CreateContext("shell_float_test", Rml::Vector2i(800, 600));
    REQUIRE(ctx != nullptr);
    auto* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("shell.css"));
    doc->Show();

    StubView view;
    Rgui::PanelHost host;
    Rgui::FloatingPanel panel;
    int dismissed = 0;
    panel.setOnDismiss([&] { ++dismissed; });
    panel.open(*doc, "notify", "Notifications", "bottom-right", &view, &host);
    REQUIRE(panel.isOpen());
    CHECK(view.mounted);
    ctx->Update();
    const float initLeft = panel.element()->GetAbsoluteLeft();
    const float initTop = panel.element()->GetAbsoluteTop();

    // Drag header to (100, 80)
    Rml::ElementList hdrs;
    panel.element()->GetElementsByClassName(hdrs, "rgui-floating-header");
    REQUIRE(!hdrs.empty());
    Rml::Dictionary ev;
    ev["button"] = 0;
    ev["mouse_x"] = initLeft + 4.f;
    ev["mouse_y"] = initTop + 4.f;
    hdrs[0]->DispatchEvent(Rml::EventId::Mousedown, ev);
    ev["mouse_x"] = 104.f;
    ev["mouse_y"] = 84.f;
    doc->DispatchEvent(Rml::EventId::Mousemove, ev);
    doc->DispatchEvent(Rml::EventId::Mouseup, ev);
    ctx->Update();
    const float draggedLeft = panel.element()->GetAbsoluteLeft();
    const float draggedTop = panel.element()->GetAbsoluteTop();
    CHECK(std::abs(draggedLeft - 100.f) < 2.f);
    CHECK(std::abs(draggedTop - 80.f) < 2.f);

    // Close & reopen remembers position
    panel.close();
    CHECK(!view.mounted);
    panel.open(*doc, "notify", "Notifications", "bottom-right", &view, &host);
    ctx->Update();
    CHECK(std::abs(panel.element()->GetAbsoluteLeft() - draggedLeft) < 2.f);

    // Reset returns to anchor
    panel.resetPosition();
    ctx->Update();
    CHECK(std::abs(panel.element()->GetAbsoluteLeft() - initLeft) < 2.f);

    // Esc dismisses
    Rml::Dictionary kd;
    kd["key_identifier"] = Rml::Input::KI_ESCAPE;
    doc->DispatchEvent(Rml::EventId::Keydown, kd);
    CHECK(!panel.isOpen());
    CHECK(dismissed == 1);

    // Reopen + outside mousedown dismisses
    panel.open(*doc, "notify", "Notifications", "bottom-right", &view, &host);
    ev["mouse_x"] = 2.f;
    ev["mouse_y"] = 2.f;
    doc->DispatchEvent(Rml::EventId::Mousedown, ev);
    CHECK(!panel.isOpen());
    CHECK(dismissed == 2);

    // Reopen + view.visible() == false closes in update(dt)
    panel.open(*doc, "notify", "Notifications", "bottom-right", &view, &host);
    view.isVisible = false;
    panel.update(0.016f);
    CHECK(!panel.isOpen());

    doc->Close();
    Rml::RemoveContext("shell_float_test");
}

TEST(ShellUi_ColorIconPopBarChoicesAndObserverSafety, Lattice::Fixture) {
    TempDir tmp("menu_icons");
    writeText(tmp.path / "badge.color.svg", "<svg/>");

    NullRender render;
    Rgui::RmlSession session(&render);
    Rml::Context* ctx = Rml::CreateContext("shell_remediation_test", Rml::Vector2i(800, 600));
    REQUIRE(ctx != nullptr);
    auto* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("shell.css"));
    doc->Show();

    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto barId = runtime.nodes.factory.folder(rootId, "bar");
    const auto grpId = runtime.nodes.factory.folder(barId, "grp");

    std::string barMode = "alpha";
    ::NodeBuild barBuild{barId, runtime.nodes};
    barBuild.param("barMode", barMode).choices({"alpha", "beta"});

    ::NodeBuild grpBuild{grpId, runtime.nodes};
    grpBuild.action("save", [] {});
    grpBuild.action("badge", [] {});

    Rgui::IconCatalog icons({tmp.path});
    Rgui::PanelHost host;
    Rgui::ShellServices sv{
        .exports = barBuild.exports(),
        .tree = barBuild.tree(),
        .icons = &icons,
    };
    Rgui::MenuRenderer menu(sv, host);
    Rgui::FloatingPanel panel;

    auto* header = doc->GetElementById("rgui-header");
    REQUIRE(header != nullptr);
    header->SetClass("hidden", false);
    menu.mountBar(*header, barId);

    // 1. Color icon vs mask icon class in popup
    Rml::ElementList triggers;
    header->GetElementsByClassName(triggers, "rgui-bar-item");
    REQUIRE(triggers.size() == 1);
    clickEl(triggers[0]);
    Rml::ElementList popups, imgs;
    doc->GetElementsByClassName(popups, "rgui-popup");
    REQUIRE(popups.size() == 1);
    popups[0]->GetElementsByTagName(imgs, "img");
    REQUIRE(imgs.size() == 2);
    CHECK(imgs[0]->IsClassSet("rgui-icon-mask"));
    CHECK(!imgs[0]->IsClassSet("rgui-icon-color"));
    CHECK(imgs[1]->IsClassSet("rgui-icon-color"));
    CHECK(!imgs[1]->IsClassSet("rgui-icon-mask"));
    menu.closePopups(0);

    // 2. choices param directly on the bar (popBar) opens without OOB/crash
    Rml::ElementList barRows;
    header->GetElementsByClassName(barRows, "rgui-menu-row");
    REQUIRE(barRows.size() == 1);
    clickEl(barRows[0]);
    CHECK(menu.isOpen());
    popups.clear();
    doc->GetElementsByClassName(popups, "rgui-popup");
    REQUIRE(popups.size() == 1);
    Rml::ElementList choiceRows;
    popups[0]->GetElementsByClassName(choiceRows, "rgui-menu-row");
    REQUIRE(choiceRows.size() == 2);
    clickEl(choiceRows[1]); // "beta"
    CHECK(barMode == "beta");
    CHECK(!menu.isOpen());

    // Re-open bar choices to verify live check icon indicator and keep open for ObserverPtr close test
    clickEl(barRows[0]);
    CHECK(menu.isOpen());
    popups.clear();
    doc->GetElementsByClassName(popups, "rgui-popup");
    REQUIRE(popups.size() == 1);
    choiceRows.clear();
    popups[0]->GetElementsByClassName(choiceRows, "rgui-menu-row");
    REQUIRE(choiceRows.size() == 2);
    CHECK(choiceRows[1]->IsClassSet("checked"));
    imgs.clear();
    choiceRows[1]->GetElementsByTagName(imgs, "img");
    REQUIRE(imgs.size() == 1);
    CHECK(imgs[0]->GetAttribute<Rml::String>("src", "") == icons.sourceFor("check"));

    // 3. Close document BEFORE destroying MenuRenderer & FloatingPanel (ObserverPtr safety)
    panel.open(*doc, "obs_test", "ObsTest");
    REQUIRE(panel.isOpen());
    doc->Close();
    Rml::RemoveContext("shell_remediation_test");
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(ShellUi_HeaderToggleKeyboardAndStateSync, Lattice::Fixture) {
    NullRender render;
    Rgui::RmlSession session(&render);
    Rml::Context* ctx = Rml::CreateContext("shell_header_sync_test", Rml::Vector2i(800, 600));
    REQUIRE(ctx != nullptr);
    auto* doc = ctx->LoadDocument(Rgui::RmlSession::resolveConfig("window.html").string());
    REQUIRE(doc != nullptr);
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("base.css"));
    Rgui::attachStylesheet(*doc, Rgui::RmlSession::resolveConfig("shell.css"));
    doc->Show();

    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto histId = runtime.nodes.factory.folder(rootId, "History");
    const auto barId = runtime.nodes.factory.folder(rootId, "bar");
    const auto leftId = runtime.nodes.factory.folder(barId, "left");
    const auto fileId = runtime.nodes.factory.folder(leftId, "file");
    const auto viewId = runtime.nodes.factory.folder(leftId, "view");
    const auto centerId = runtime.nodes.factory.folder(barId, "center");
    const auto rightId = runtime.nodes.factory.folder(barId, "right");

    int64_t undoCount = 0;
    int undoCalls = 0;
    ::NodeBuild histBuild{histId, runtime.nodes};
    histBuild.param("undoCount", undoCount);
    histBuild.action("undo", [&] { ++undoCalls; });

    ::NodeBuild fileBuild{fileId, runtime.nodes};
    fileBuild.action("save", [] {});
    ::NodeBuild viewBuild{viewId, runtime.nodes};
    viewBuild.action("reset", [] {});

    ::NodeBuild centerBuild{centerId, runtime.nodes};
    centerBuild.allowAliases();
    REQUIRE(centerBuild.exports().addAlias(centerId, "undo", "/History/undo").ok());

    ::NodeBuild rightBuild{rightId, runtime.nodes};
    rightBuild.action("maximize", [] {});

    Rgui::IconCatalog icons;
    Rgui::PanelHost host;
    Rgui::ShellServices sv{
        .exports = histBuild.exports(),
        .tree = histBuild.tree(),
        .icons = &icons,
    };
    Rgui::MenuRenderer menu(sv, host);
    auto* header = doc->GetElementById("rgui-header");
    REQUIRE(header != nullptr);
    header->SetClass("hidden", false);
    menu.mountBar(*header, barId);

    // 1. Toggle-click on active bar item closes popup instead of reopening
    Rml::ElementList triggers;
    header->GetElementsByClassName(triggers, "rgui-bar-item");
    REQUIRE(triggers.size() == 2);
    clickEl(triggers[0]);
    CHECK(menu.isOpen());
    CHECK(triggers[0]->IsClassSet("open"));
    clickEl(triggers[0]);
    CHECK(!menu.isOpen());
    CHECK(!triggers[0]->IsClassSet("open"));

    // 2. ArrowRight / ArrowLeft cycle between top-level header categories
    clickEl(triggers[0]);
    CHECK(triggers[0]->IsClassSet("open"));
    Rml::Dictionary kd;
    kd["key_identifier"] = Rml::Input::KI_RIGHT;
    doc->DispatchEvent(Rml::EventId::Keydown, kd);
    CHECK(menu.isOpen());
    CHECK(triggers[1]->IsClassSet("open"));
    kd["key_identifier"] = Rml::Input::KI_LEFT;
    doc->DispatchEvent(Rml::EventId::Keydown, kd);
    CHECK(triggers[0]->IsClassSet("open"));
    menu.closePopups(0);

    // 3. Live bar state sync: undoCount == 0 disables undo, maximize swaps to restore
    Rml::ElementList barRows;
    header->GetElementsByClassName(barRows, "rgui-menu-row");
    REQUIRE(barRows.size() == 2);
    CHECK(barRows[0]->IsClassSet("disabled"));
    clickEl(barRows[0]);
    CHECK(undoCalls == 0);

    undoCount = 2;
    CHECK(menu.sync(true));
    CHECK(!barRows[0]->IsClassSet("disabled"));
    clickEl(barRows[0]);
    CHECK(undoCalls == 1);

    Rml::ElementList maxImgs;
    barRows[1]->GetElementsByTagName(maxImgs, "img");
    REQUIRE(maxImgs.size() == 1);
    CHECK(maxImgs[0]->GetAttribute<Rml::String>("src", "") == icons.sourceFor("restore"));
    CHECK(menu.sync(false));
    CHECK(maxImgs[0]->GetAttribute<Rml::String>("src", "") == icons.sourceFor("maximize"));
    CHECK(!menu.sync(false));

    doc->Close();
    Rml::RemoveContext("shell_header_sync_test");
    runtime.nodes.ops.destroyBranch(rootId);
}
