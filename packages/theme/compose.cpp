#include <Lattice/Composition.hpp>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/FileVariants.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <theme/Palette.hpp>
#include <theme/Stylesheets.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Theme",
    .name = "Theme",
    .description = "Application appearance: shared color palette for CLI and Wgui, CSS themes, and snippets",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
};

extern "C" void compose(NodeBuild root) {
    auto look = root.construct<Theme::Stylesheets>(
        std::vector<std::filesystem::path>{"config/themes/snippets", "user/config/themes/snippets"});

    // The palette of the process (`TextTheme::system()`) on its own node, a param per base color — those of
    // `TextTheme::defaults()`: the console and Logger color with it, pages of Wgui read the params. Colors of modules
    // (CLI's marks, the background of scenes) are params of their own nodes that follow these by default. Ready
    // palettes are variants of [Theme.palette], chosen by `Theme/palette`.
    auto& system = Lattice::TextTheme::system();
    const auto base = Lattice::TextTheme::defaults();
    auto palette = root.emplace<Theme::Palette>("palette", system);
    for (auto& entry : system.entries())
        if (base.find(entry.name) != Lattice::TextTheme::InvalidTextStyleId) palette.param(entry.name, entry.style);

    // Serialization discovers the style variants. Wgui consumes the file accepted by this binding.
    root.emplace<Lattice::FileVariants>("styleVariants", "style", std::vector<std::string>{".css"},
                                        [](const std::filesystem::path& file) -> Lattice::ParamResult {
                                            std::error_code error;
                                            if (!std::filesystem::is_regular_file(file, error))
                                                return Lattice::reject(Lattice::ParamError::Invalid,
                                                                       "Stylesheet is missing");
                                            return {};
                                        });
    look.param("font", look->fonts().ui).choices(look->fonts().uiChoices());
    look.param("font_mono", look->fonts().mono).choices(look->fonts().monoChoices());
    look.param("font_size", look->fonts().size).range(int64_t{8}, int64_t{36}).unit("px");
    look.param("scale", look->scale()).range(int64_t{50}, int64_t{250}).unit("%");
    for (auto& snippet : look->snippets())
        if (snippet.name != "style" && snippet.name != "palette" && snippet.name != "font" &&
            snippet.name != "font_mono" && snippet.name != "font_size" && snippet.name != "scale")
            look.param(snippet.name, snippet.enabled);
        else
            Lattice::Message::warning("Theme", "snippet '{}' has the name of another param: skipped", snippet.name);
}
