#include <Lattice/Composition.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <theme/Stylesheets.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Theme",
    .version = {1, 0, 0},
};

extern "C" void compose(NodeBuild root) {
    auto look =
        root.construct<Theme::Stylesheets>(std::vector<std::filesystem::path>{"config/themes", "user/config/themes"});

    // The palette of the process (`TextTheme::system()`), a param per style: the console and Logger color with it,
    // pages of Wgui read the params. Ready palettes are variants of the section [Theme].
    for (auto& entry : Lattice::TextTheme::system().entries()) look.param(entry.name, entry.style);

    // Stylesheets of Wgui by name, found when the branch is built: the theme, and a flag per snippet over it.
    // `theme` is the choice of the palette (Serialization names it after the section [Theme]).
    look.param("style", &Theme::Stylesheets::style).choices(look->themes());
    for (auto& snippet : look->snippets())
        if (snippet.name != "style" && snippet.name != "theme" && !Lattice::TextTheme::system().findStyle(snippet.name))
            look.param(snippet.name, snippet.enabled);
        else
            Logger::warning("Theme", "snippet '{}' has the name of another param: skipped", snippet.name);
}
