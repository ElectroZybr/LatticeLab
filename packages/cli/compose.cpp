#include <Lattice/Composition.hpp>
#include <cli/CLI.hpp>
#include <cli/LocalTerminal.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <stdio/FileVariants.hpp>
#include <stdio/IOSubsystem.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "CLI",
    .name = "Command-Line Interface",
    .description = "Interactive runtime console for tree navigation, parameters, actions, and remote sessions",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
};

namespace {
void exportStyle(Lattice::ObjectBuild<Console::LocalTerminal>& terminal) {
    auto& style = terminal->style();
    terminal.param("prompt", style.prompt);
    terminal.param("prompt_color", style.promptColor);
    terminal.param("path_color", style.pathColor);
}
}

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<IOSubsystem>();
    auto keys = root.emplace<Console::KeyBindings, Lattice::Table>("keys");
    Lattice::exportTable(keys);
    keys.action("edit", &Console::KeyBindings::edit, {"verb", "triggers"});
    root.emplace<FileVariants>(
        "bindsVariants", "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [target = keys.get(), files = io.ref().get()](const std::filesystem::path& file) {
            return target->loadPreset(*files, file);
        },
        FileVariants::Editing{[target = keys.get()] { return target->capture(); },
                              [target = keys.get()] { return target->changes(); }});

    auto local = root.emplace<Console::LocalTerminal, Console::Terminal>("local", keys);
    exportStyle(local);

    // Shared: Nodes finds it for `session` and builds the terminals of sessions other nodes open here.
    auto cli = root.constructShared<Console::CLI>(root.exports(), root.tree(), root.statuses(), root.id());

    // Colors of its marks in the shared text theme (its markup names them); the palette's by default: config/cli.toml.
    auto& theme = Lattice::TextTheme::system();
    cli.param("param_color", theme.style(theme.find("param")));
    cli.param("action_color", theme.style(theme.find("action")));

    cli.globalAction("ls", &Console::CLI::showList);
    cli.globalAction("help", &Console::CLI::showHelp);
    cli.globalAction("cd", &Console::CLI::changeDirectory, {"path"});
    cli.globalAction("tree", &Console::CLI::showTree, {"pattern"});
    cli.globalAction("exports", &Console::CLI::showExports, {"pattern"});
    cli.globalAction("logo", &Console::CLI::showLogo);
    cli.globalAction("sysinfo", &Console::CLI::showSystemInfo);
    cli.onMaintain(&Console::CLI::processCommands);
    cli.service(&Console::CLI::run, &Console::CLI::requestStop);
}

// CLI serves the terminals currently below its branch.
extern "C" void configure(NodeConfigure root) {
    root.self<Console::CLI>()->setTerminals(root.children<Console::Terminal>());
}
