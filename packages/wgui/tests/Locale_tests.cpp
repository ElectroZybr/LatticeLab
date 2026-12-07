#include <lattice-test/Tests.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdio/IOSubsystem.hpp>
#include <stdio/JsonParser.hpp>
#include <stdio/TomlParser.hpp>
#include <stdio/YamlParser.hpp>
#include <string>
#include <string_view>
#include <wgui/Locale.hpp>

namespace {

struct TempDir {
    std::filesystem::path root;

    explicit TempDir(std::string_view tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root =
            std::filesystem::temp_directory_path() / ("wgui-locale-" + std::string(tag) + "-" + std::to_string(stamp));
        std::filesystem::create_directories(root);
    }

    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    std::filesystem::path write(const std::filesystem::path& relative, std::string_view content) const {
        const auto path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << content;
        return path;
    }
};

struct TestIO {
    TomlParser toml;
    YamlParser yaml;
    JsonParser json;
    IOSubsystem io{{&toml, &yaml, &json}};
};

}

TEST(Wgui_LocaleMergesLayersFormatsAndFallbacks, Lattice::Fixture) {
    TempDir dir("merge");
    TestIO files;

    dir.write("pkg-wgui/en/shell.toml", R"(
[meta]
name = "English"

[messages]
"connection.offline" = "Offline"
"panel.close" = "Close"
)");
    dir.write("pkg-lattice/en/tree.toml", R"(
[messages]
title = "Tree"
empty = "Nothing found"
[messages.items]
one = "{count} item"
other = "{count} items"
)");
    dir.write("pkg-lattice/ru/tree.toml", R"(
[meta]
name = "Русский"
fallback = "en"

[messages]
title = "Дерево"
)");
    dir.write("project/ru/lattice-wgui/tree.yaml", R"(
messages:
  empty: "Пусто"
)");
    dir.write("user/de.toml", R"(
[meta]
name = "Deutsch"
fallback = "en"

[messages.lattice-wgui.tree]
title = "Baum-alt"
empty = "Nichts"
)");
    dir.write("user/de/lattice-wgui/tree.json", R"({
  "messages": { "title": "Baum" }
})");

    const std::vector<Wgui::LocaleCatalog::Root> roots{
        {dir.root / "pkg-wgui", "wgui"},
        {dir.root / "pkg-lattice", "lattice-wgui"},
        {dir.root / "project", ""},
        {dir.root / "user", ""},
    };
    Wgui::LocaleCatalog catalog(files.io, "en", roots);

    CHECK(catalog.current() == "en");
    CHECK((catalog.choices() == std::vector<std::string>{"de", "en", "ru"}));

    REQUIRE(catalog.select("ru").ok());
    const auto ru = catalog.payload();
    CHECK(ru.at("locale") == "ru");
    CHECK(ru.at("messages").at("lattice-wgui.tree.title") == "Дерево");
    CHECK(ru.at("messages").at("lattice-wgui.tree.empty") == "Пусто");
    CHECK(ru.at("messages").at("wgui.shell.panel.close") == "Close");
    CHECK(ru.at("messages").at("lattice-wgui.tree.items").is_object());
    CHECK(ru.at("messages").at("lattice-wgui.tree.items").at("one") == "{count} item");

    REQUIRE(catalog.select("de").ok());
    const auto de = catalog.payload();
    CHECK(de.at("messages").at("lattice-wgui.tree.title") == "Baum");
    CHECK(de.at("messages").at("lattice-wgui.tree.empty") == "Nichts");
    CHECK(de.at("messages").at("wgui.shell.connection.offline") == "Offline");

    const auto rejected = catalog.select("zz");
    CHECK(!rejected.ok());
    CHECK(rejected.rejection().code == Lattice::ParamError::Choice);
}

TEST(Wgui_LocalePollDetectsAdditionsEditsRemovalsAndBrokenFiles, Lattice::Fixture) {
    TempDir dir("poll");
    TestIO files;

    const auto enFile = dir.write("pkg/en/tree.toml", "[messages]\ntitle = \"Tree\"\n");
    const std::vector<Wgui::LocaleCatalog::Root> roots{
        {dir.root / "pkg", "lattice-wgui"},
        {dir.root / "user", ""},
    };
    Wgui::LocaleCatalog catalog(files.io, "en", roots);
    CHECK(catalog.payload().at("messages").at("lattice-wgui.tree.title") == "Tree");
    CHECK(!catalog.poll());

    const auto frFile =
        dir.write("user/fr.toml", "[meta]\nname = \"Français\"\n[messages.lattice-wgui.tree]\ntitle = \"Arbre\"\n");
    const auto revBeforeAdd = catalog.revision();
    REQUIRE(catalog.poll());
    CHECK(catalog.revision() > revBeforeAdd);
    CHECK((catalog.choices() == std::vector<std::string>{"en", "fr"}));
    REQUIRE(catalog.select("fr").ok());
    CHECK(catalog.payload().at("messages").at("lattice-wgui.tree.title") == "Arbre");

    // Broken user edit does not crash and falls back to valid English entries.
    dir.write("user/fr.toml", "[messages\nbroken toml = ");
    std::filesystem::last_write_time(frFile, std::filesystem::last_write_time(frFile) + std::chrono::seconds(2));
    REQUIRE(catalog.poll());
    CHECK(catalog.payload().at("messages").at("lattice-wgui.tree.title") == "Tree");

    // Removing the active locale file falls back cleanly to default "en".
    std::filesystem::remove(frFile);
    REQUIRE(catalog.poll());
    CHECK(catalog.current() == "en");
    CHECK((catalog.choices() == std::vector<std::string>{"en"}));
    (void)enFile;
}

TEST(Wgui_LocaleHandlesFallbackCycles, Lattice::Fixture) {
    TempDir dir("cycle");
    TestIO files;

    dir.write("user/a.toml", "[meta]\nfallback = \"b\"\n[messages.wgui.shell]\na = \"A\"\n");
    dir.write("user/b.toml", "[meta]\nfallback = \"a\"\n[messages.wgui.shell]\nb = \"B\"\n");
    dir.write("user/en.toml", "[messages.wgui.shell]\nen = \"EN\"\n");

    Wgui::LocaleCatalog catalog(files.io, "en", {{dir.root / "user", ""}});
    REQUIRE(catalog.select("a").ok());
    const auto payload = catalog.payload();
    CHECK(payload.at("messages").at("wgui.shell.a") == "A");
    CHECK(payload.at("messages").at("wgui.shell.b") == "B");
    CHECK(payload.at("messages").at("wgui.shell.en") == "EN");
}
