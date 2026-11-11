#include <Lattice/Composition.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <theme/Palette.hpp>
#include <theme/Stylesheets.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Theme",
    .version = {1, 0, 0},
};

extern "C" void compose(NodeBuild root) {
    auto look =
        root.construct<Theme::Stylesheets>(std::vector<std::filesystem::path>{"config/themes", "user/config/themes"});

    // The palette of the process (`TextTheme::system()`) on its own node, a param per style: the console and Logger
    // color with it, pages of Wgui read the params. Ready palettes are variants of [Theme.palette], chosen by
    // `Theme/palette`. A style that is another by default (`scene` → `bg`) follows its param until it is given its own
    // color.
    auto& system = Lattice::TextTheme::system();
    auto palette = root.emplace<Theme::Palette>("palette", system);
    std::vector<std::pair<Lattice::ParamBuild<Lattice::TextStyle>, std::string>> following;
    for (auto& entry : system.entries()) {
        auto param = palette.param(entry.name, entry.style);
        if (!entry.follows.empty() && system.findStyle(entry.follows)) following.emplace_back(param, entry.follows);
    }
    for (auto& [param, followed] : following) param.follows(followed);

    // Stylesheets of Wgui by name, found when the branch is built: the theme, and a flag per snippet over it.
    // `palette` is the choice of the palette (Serialization puts it here, next to the child it chooses for).
    look.param("style", &Theme::Stylesheets::style).choices(look->themes());
    for (auto& snippet : look->snippets())
        if (snippet.name != "style" && snippet.name != "palette")
            look.param(snippet.name, snippet.enabled);
        else
            Logger::warning("Theme", "snippet '{}' has the name of another param: skipped", snippet.name);
}
