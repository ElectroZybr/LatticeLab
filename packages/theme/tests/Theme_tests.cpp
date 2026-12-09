#include <lattice-test/Tests.hpp>
#include <theme/Fonts.hpp>
#include <theme/Stylesheets.hpp>
#include <theme/platform/Platform.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

struct TempFontsDir {
    std::filesystem::path root;

    explicit TempFontsDir(const std::string& prefix)
        : root(std::filesystem::temp_directory_path() /
               (prefix + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }

    ~TempFontsDir() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    void touch(const std::string& rel) const {
        const auto file = root / rel;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream out(file);
        out << "font";
    }
};

}

TEST(Theme_ConfigFontsDiscoveryOrderingAndDeduplication, Lattice::Fixture) {
    TempFontsDir dir("theme-fonts");
    dir.touch("pkg/First.ttf");
    dir.touch("pkg/ignored.txt");
    dir.touch("config/Second.otf");
    dir.touch("user/First.woff2");
    dir.touch("user/Third.woff");

    const Theme::Fonts fonts({dir.root / "pkg", dir.root / "config", dir.root / "user"}, false);
    REQUIRE(fonts.size == 13);
    const std::vector<std::string> expectedConfig{"First", "Second", "Third"};
    CHECK(fonts.configFonts() == expectedConfig);
    CHECK(fonts.uiChoices() == expectedConfig);
    CHECK(fonts.monoChoices() == expectedConfig);
    CHECK(fonts.ui == "First");
    CHECK(fonts.mono == "First");
}

TEST(Theme_SystemFontsPickRealDefaultAndRemainUnique, Lattice::Fixture) {
    const auto sys = Theme::Platform::systemFonts();
    CHECK(!sys.all.empty());
    CHECK(!sys.defaultUi.empty());
    CHECK(!sys.defaultMono.empty());

    const Theme::Fonts fonts({}, true);
    CHECK(fonts.ui == sys.defaultUi);
    CHECK(fonts.mono == sys.defaultMono);
    CHECK(std::ranges::find(fonts.uiChoices(), fonts.ui) != fonts.uiChoices().end());
    CHECK(std::ranges::find(fonts.monoChoices(), fonts.mono) != fonts.monoChoices().end());

    auto sorted = fonts.uiChoices();
    std::ranges::sort(sorted);
    CHECK(std::ranges::adjacent_find(sorted) == sorted.end());

    const Theme::Stylesheets styles({});
    CHECK(styles.scale() == 100);
}
