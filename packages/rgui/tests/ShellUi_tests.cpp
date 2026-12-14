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
#include <rgui/ui/views/Views.hpp>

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
    barBuild.action("save", [] {});
    barBuild.action("badge", [] {});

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

    // 1. Color icon vs mask icon class on top bar; dropdown popup rows stay iconless
    Rml::ElementList barRows;
    header->GetElementsByClassName(barRows, "rgui-menu-row");
    REQUIRE(barRows.size() == 3);
    Rml::ElementList saveImgs, badgeImgs;
    barRows[1]->GetElementsByTagName(saveImgs, "img");
    barRows[2]->GetElementsByTagName(badgeImgs, "img");
    REQUIRE(saveImgs.size() == 1);
    REQUIRE(badgeImgs.size() == 1);
    CHECK(saveImgs[0]->IsClassSet("rgui-icon-mask"));
    CHECK(!saveImgs[0]->IsClassSet("rgui-icon-color"));
    CHECK(badgeImgs[0]->IsClassSet("rgui-icon-color"));
    CHECK(!badgeImgs[0]->IsClassSet("rgui-icon-mask"));

    Rml::ElementList triggers;
    header->GetElementsByClassName(triggers, "rgui-bar-item");
    REQUIRE(triggers.size() == 1);
    clickEl(triggers[0]);
    Rml::ElementList popups, imgs;
    doc->GetElementsByClassName(popups, "rgui-popup");
    REQUIRE(popups.size() == 1);
    popups[0]->GetElementsByTagName(imgs, "img");
    CHECK(imgs.empty());
    menu.closePopups(0);

    // 2. choices param directly on the bar (popBar) opens without OOB/crash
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

    // Re-open bar choices to verify checked class without checkmark img and keep open for ObserverPtr close test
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
    CHECK(imgs.empty());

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

TEST(ShellUi_InputTextSelectionAndReadonly, Lattice::Fixture) {
    static NullRender nullRender;
    Rgui::RmlSession session(&nullRender);
    auto* ctx = Rml::CreateContext("selection_and_menu_test", Rml::Vector2i(800, 400));
    REQUIRE(ctx != nullptr);

    Rgui::ThemeSync theme;
    const std::array<std::filesystem::path, 3> sheets{
        Rgui::RmlSession::resolveConfig("base.css"),
        Rgui::RmlSession::resolveConfig("shell.css"),
        Rgui::RmlSession::resolveConfig("controls.css"),
    };

    auto* doc = ctx->LoadDocumentFromMemory(
        "<rml><head></head><body>"
        "<div style='padding:12dp;width:260dp;'>"
        "<div class='rgui-value-input'><input id='inp' type='text' class='rgui-input' value='hello world'/></div>"
        "</div>"
        "<div id='rgui-header' class='rgui-header'>"
        "<div id='rgui-header-left' class='rgui-bar-zone'></div>"
        "<div id='rgui-header-center' class='rgui-bar-zone'></div>"
        "<div id='rgui-header-right' class='rgui-bar-zone'></div>"
        "</div></body></rml>");
    REQUIRE(doc != nullptr);
    if (auto sheet = theme.sharedStylesheet(sheets)) doc->SetStyleSheetContainer(std::move(sheet));
    doc->Show();
    ctx->Update();

    auto* rawInp = doc->GetElementById("inp");
    auto* inp = dynamic_cast<Rml::ElementFormControlInput*>(rawInp);
    REQUIRE(inp != nullptr);

    // Programmatic selection and selection highlight CSS check
    inp->Focus();
    inp->SetSelectionRange(0, 5);
    ctx->Update();
    int s0 = -1, s1 = -1;
    Rml::String selText;
    inp->GetSelection(&s0, &s1, &selText);
    CHECK(s0 == 0);
    CHECK(s1 == 5);
    CHECK(selText == "hello");

    Rml::Element* selEl = nullptr;
    for (int i = 0; i < rawInp->GetNumChildren(true); ++i) {
        if (auto* ch = rawInp->GetChild(i); ch && ch->GetTagName() == "selection") {
            selEl = ch;
            break;
        }
    }
    REQUIRE(selEl != nullptr);
    const auto bg = selEl->GetProperty<Rml::Colourb>("background-color");
    CHECK(bg.alpha > 0);

    // Simulated mouse drag selection on input
    inp->SetSelectionRange(0, 0);
    const float y = rawInp->GetAbsoluteTop() + rawInp->GetOffsetHeight() * 0.5f;
    const float xStart = rawInp->GetAbsoluteLeft() + 2.0f;
    const float xEnd = rawInp->GetAbsoluteLeft() + 60.0f;
    ctx->ProcessMouseMove(int(xStart), int(y), 0);
    ctx->ProcessMouseButtonDown(0, 0);
    ctx->Update();
    ctx->ProcessMouseMove(int(xEnd), int(y), 0);
    ctx->Update();
    ctx->ProcessMouseButtonUp(0, 0);
    ctx->Update();
    int d0 = -1, d1 = -1;
    Rml::String dragText;
    inp->GetSelection(&d0, &d1, &dragText);
    CHECK(d1 > d0);
    CHECK(!dragText.empty());

    // Menu verification: dropdown rows have no icons; close/quit get class selectors
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wmId = runtime.nodes.factory.folder(rootId, "WindowManager");
    const auto rguiId = runtime.nodes.factory.folder(rootId, "Rgui");
    const auto barId = runtime.nodes.factory.folder(rguiId, "bar");
    const auto leftId = runtime.nodes.factory.folder(barId, "left");
    const auto fileId = runtime.nodes.factory.folder(leftId, "file");
    const auto viewId = runtime.nodes.factory.folder(leftId, "view");
    const auto panelsId = runtime.nodes.factory.folder(viewId, "panels");
    const auto wsId = runtime.nodes.factory.folder(leftId, "workspace");
    const auto rightId = runtime.nodes.factory.folder(barId, "right");

    MockDocIO io;
    Rgui::LocaleCatalog locales(&io, "en");
    REQUIRE((locales.choices() == std::vector<std::string>{"en", "ru"}));

    std::string loc = locales.current();
    ::NodeBuild wmBuild{wmId, runtime.nodes};
    wmBuild.action("quit", [] {});
    wmBuild.action("close", [] {});
    wmBuild.param("locale", loc).choices(locales.choices()).setter([&](const std::string& code) {
        auto res = locales.select(code);
        if (res.ok()) loc = locales.current();
        return res;
    });
    ::NodeBuild fileBuild{fileId, runtime.nodes};
    fileBuild.allowAliases();
    REQUIRE(fileBuild.exports().addAlias(fileId, "quit", "/WindowManager/quit").ok());
    ::NodeBuild panelsBuild{panelsId, runtime.nodes};
    panelsBuild.allowAliases();
    REQUIRE(panelsBuild.exports().addAlias(panelsId, "scene", "/WindowManager/quit").ok());
    ::NodeBuild wsBuild{wsId, runtime.nodes};
    wsBuild.allowAliases();
    REQUIRE(wsBuild.exports().addAlias(wsId, "language", "/WindowManager/locale").ok());
    ::NodeBuild rightBuild{rightId, runtime.nodes};
    rightBuild.allowAliases();
    REQUIRE(rightBuild.exports().addAlias(rightId, "close", "/WindowManager/close").ok());

    Rgui::IconCatalog icons;
    Rgui::PanelHost host;
    Rgui::ShellServices sv{
        .exports = fileBuild.exports(), .tree = fileBuild.tree(), .locales = &locales, .icons = &icons};
    Rgui::MenuRenderer menu(sv, host);
    auto* header = doc->GetElementById("rgui-header");
    REQUIRE(header != nullptr);
    menu.mountBar(*header, barId);

    Rml::ElementList triggers;
    header->GetElementsByClassName(triggers, "rgui-bar-item");
    REQUIRE(triggers.size() == 3);
    triggers[0]->DispatchEvent(Rml::EventId::Mouseover, {});
    REQUIRE(menu.isOpen());
    Rml::ElementList popupRows;
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 1);
    CHECK(std::abs(popupRows[0]->GetAbsoluteLeft()) < 1.0f);
    clickEl(triggers[0]);
    CHECK(menu.isOpen());
    clickEl(triggers[0]);
    REQUIRE(!menu.isOpen());
    clickEl(triggers[0]);
    REQUIRE(menu.isOpen());
    // Click-opened menu stays pinned when mouse moves outside the menu bounds.
    ctx->ProcessMouseMove(1100, 600, 0);
    ctx->Update();
    CHECK(menu.isOpen());
    menu.closePopups(0);

    // EventScope survives clearing itself inside a click handler (no UAF).
    {
        Rgui::Ui::EventScope selfClearScope;
        int selfClearCalls = 0;
        auto* selfBtn = doc->AppendChild(doc->CreateElement("div"));
        selfClearScope.on(selfBtn, Rml::EventId::Click, [&](Rml::Event&) {
            ++selfClearCalls;
            selfClearScope.clear();
        });
        clickEl(selfBtn);
        CHECK(selfClearCalls == 1);
        doc->RemoveChild(selfBtn);
    }
    clickEl(triggers[0]);
    REQUIRE(menu.isOpen());

    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 1);
    Rml::ElementList dropRows;
    popupRows[0]->GetElementsByClassName(dropRows, "rgui-menu-row");
    REQUIRE(dropRows.size() == 1);
    CHECK(!dropRows[0]->IsClassSet("danger"));
    Rml::ElementList dropImgs;
    dropRows[0]->GetElementsByTagName(dropImgs, "img");
    CHECK(dropImgs.empty());

    // Hovering View with a submenu child opens depth-0 only (no cascade), and re-hovering submenu row does not flicker.
    ctx->ProcessMouseMove(0, 0, 0);
    triggers[1]->DispatchEvent(Rml::EventId::Mouseover, {});
    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 1);
    auto* panelsRow = popupRows[0]->QuerySelector(".rgui-menu-row");
    REQUIRE(panelsRow != nullptr);
    panelsRow->DispatchEvent(Rml::EventId::Mouseover, {});
    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 2);
    auto* subPopup = popupRows[1];
    panelsRow->DispatchEvent(Rml::EventId::Mouseover, {});
    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 2);
    CHECK(popupRows[1] == subPopup);
    menu.closePopups(0);

    // Language param with .choices() renders an enabled submenu containing en and ru
    triggers[2]->DispatchEvent(Rml::EventId::Mouseover, {});
    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 1);
    auto* langRow = popupRows[0]->QuerySelector(".rgui-menu-row");
    REQUIRE(langRow != nullptr);
    CHECK(!langRow->IsClassSet("disabled"));
    langRow->DispatchEvent(Rml::EventId::Mouseover, {});
    popupRows.clear();
    doc->GetElementsByClassName(popupRows, "rgui-popup");
    REQUIRE(popupRows.size() == 2);
    Rml::ElementList langChoices;
    popupRows[1]->GetElementsByClassName(langChoices, "rgui-menu-row");
    REQUIRE(langChoices.size() == 2);
    clickEl(langChoices[1]);
    CHECK(locales.current() == "ru");

    Rml::ElementList closeBtns;
    header->GetElementsByClassName(closeBtns, "rgui-menu-close");
    REQUIRE(closeBtns.size() == 1);

    // Locked ParamField creates selectable read-only <input> that blocks edits
    int64_t lockedSteps = 540;
    const auto roNodeId = runtime.nodes.factory.folder(rootId, "roNode");
    ::NodeBuild roBuild{roNodeId, runtime.nodes};
    roBuild.param("steps", lockedSteps).locked();
    const auto stepsId = roBuild.exports().find(roNodeId, "steps");
    REQUIRE(stepsId != Lattice::InvalidExportId);
    Rgui::Ui::EventScope roScope;
    auto roField = Rgui::Ui::ParamField(*doc, roScope, roBuild.exports(), stepsId);
    REQUIRE(roField.row != nullptr);
    Rml::ElementList roInputs;
    roField.row->GetElementsByClassName(roInputs, "rgui-readonly");
    REQUIRE(roInputs.size() == 1);
    auto* roInp = dynamic_cast<Rml::ElementFormControlInput*>(roInputs[0]);
    REQUIRE(roInp != nullptr);
    CHECK(roInp->GetValue() == "540");
    ctx->Update();
    roInp->Focus();
    roInp->SetSelectionRange(0, 3);
    int r0 = -1, r1 = -1;
    Rml::String roSel;
    roInp->GetSelection(&r0, &r1, &roSel);
    CHECK(roSel == "540");
    ctx->ProcessTextInput(static_cast<Rml::Character>('x'));
    ctx->ProcessKeyDown(Rml::Input::KI_BACK, 0);
    ctx->Update();
    CHECK(roInp->GetValue() == "540");

    // Linked ParamField renders editor + unlink button + source nav; modified ParamField renders revert button
    std::string srcColor = "#1b1b1f", linkedColor;
    roBuild.param("srcColor", srcColor);
    roBuild.param("bgColor", linkedColor);
    const auto bgId = roBuild.exports().find(roNodeId, "bgColor");
    REQUIRE(bgId != Lattice::InvalidExportId);
    REQUIRE(roBuild.exports().link(bgId, "/roNode/srcColor").ok());
    Lattice::NodeId navDest = Lattice::InvalidNodeId;
    int reverted = 0;
    auto linkedField = Rgui::Ui::ParamField(
        *doc, roScope, roBuild.exports(), bgId, nullptr, {}, [&](Lattice::NodeId d) { navDest = d; }, false);
    REQUIRE(linkedField.row != nullptr);
    CHECK(linkedField.row->IsClassSet("linked"));
    CHECK(linkedField.row->QuerySelector(".rgui-param-unlink") != nullptr);
    CHECK(linkedField.row->QuerySelector(".rgui-color-picker") != nullptr);
    CHECK(linkedField.row->QuerySelector(".rgui-link-chip") == nullptr);
    if (auto* srcLbl = linkedField.row->QuerySelector(".rgui-param-source")) {
        clickEl(srcLbl);
        CHECK(navDest == roNodeId);
    }
    const auto srcId = roBuild.exports().find(roNodeId, "srcColor");
    auto revField =
        Rgui::Ui::ParamField(*doc, roScope, roBuild.exports(), srcId, nullptr, {}, {}, true, [&] { ++reverted; });
    REQUIRE(revField.row != nullptr);
    auto* revBtn = revField.row->QuerySelector(".rgui-param-revert");
    REQUIRE(revBtn != nullptr);
    clickEl(revBtn);
    CHECK(reverted == 1);

    roScope.clear();
    doc->Close();
    Rml::RemoveContext("selection_and_menu_test");
    runtime.nodes.ops.destroyBranch(rootId);
}
