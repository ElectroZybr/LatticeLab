#include <Lattice/Composition.hpp>
#include <Lattice/kernel/FileExports.hpp>
#include <lattice-tools/FileSet.hpp>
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

namespace {

Lattice::ParamResult requireCssFile(const std::filesystem::path& file) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error))
        return Lattice::reject(Lattice::ParamError::Invalid, "Stylesheet is missing");
    return {};
}

} // namespace

extern "C" void compose(Lattice::NodeBuild root) {
    auto look = root.construct<Theme::Stylesheets>();

    // The palette of the process (`TextTheme::system()`) on its own node, a param per base color — those of
    // `TextTheme::defaults()`: the console and Logger color with it, pages of Wgui read the params. Colors of modules
    // (CLI's marks, the background of scenes) are params of their own nodes that follow these by default. Ready
    // palettes are variants of [Theme.palette], chosen by `Theme/palette`.
    auto& system = Lattice::TextTheme::system();
    const auto base = Lattice::TextTheme::defaults();
    auto palette = root.emplace<Theme::Palette>("palette", system);
    for (auto& entry : system.entries())
        if (base.find(entry.name) != Lattice::TextTheme::InvalidTextStyleId) palette.param(entry.name, entry.style);

    // Serialization indexes `theme/style` and `theme/snippets` across package, project, and user layers.
    auto style =
        root.emplace<Lattice::FileVariants>("style", std::vector<std::string>{".css"},
                                            [](const std::filesystem::path& file) { return requireCssFile(file); });
    Lattice::exportFileVariants(style);

    auto snippets = root.emplace<Lattice::FileSet>("snippets", std::vector<std::string>{".css"},
                                                   [](const std::filesystem::path& file, bool enabled) {
                                                       return enabled ? requireCssFile(file) : Lattice::ParamResult{};
                                                   });
    Lattice::exportFileSet(snippets);

    look.param("font", look->fonts().ui).choices(look->fonts().uiChoices());
    look.param("font_mono", look->fonts().mono).choices(look->fonts().monoChoices());
    look.param("font_size", look->fonts().size).range(int64_t{8}, int64_t{36}).unit("px");
    look.param("scale", look->scale()).range(int64_t{50}, int64_t{250}).unit("%");
}
