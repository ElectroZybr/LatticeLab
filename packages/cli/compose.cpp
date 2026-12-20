#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/FileExports.hpp>
#include <cli/AttachServer.hpp>
#include <cli/CLI.hpp>
#include <cli/LocalTerminal.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/FileVariants.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "CLI",
    .name = "Command-Line Interface",
    .description = "Interactive runtime console for tree navigation, parameters, actions, and remote sessions",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
};

namespace {

class AttachHost final {
public:
    AttachHost(Console::CLI& cli, Lattice::Collection<Console::Terminal> terminals, Lattice::StatusView statuses,
               Lattice::NodeId cliId)
        : cli_(cli), terminals_(terminals), statuses_(statuses), cliId_(cliId) {}

    const std::string& address() const noexcept { return server_.address(); }

    std::optional<Console::AttachServer::PendingSession> takePending() { return std::exchange(pending_, std::nullopt); }

    void maintain() {
        const auto status = statuses_.status(cliId_);
        const bool isHost = status && status->detail == "host";
        cli_.setStayOpen(!isHost);

        server_.poll();
        while (auto next = server_.takePending()) {
            pending_ = std::move(*next);
            const std::string name = std::format("session-{}", nextId_++);
            try {
                terminals_.add(name, "CLI::Attached");
                attached_.push_back(name);
            } catch (...) { pending_.reset(); }
        }

        std::erase_if(attached_, [&](const std::string& name) {
            auto ref = terminals_.find(name);
            if (!ref) return true;
            auto* stream = dynamic_cast<Console::StreamTerminal*>(ref.get());
            if (!stream || stream->done()) {
                terminals_.remove(ref.id());
                return true;
            }
            return false;
        });
    }

private:
    Console::CLI& cli_;
    Lattice::Collection<Console::Terminal> terminals_;
    Lattice::StatusView statuses_;
    Lattice::NodeId cliId_;
    Console::AttachServer server_;
    std::optional<Console::AttachServer::PendingSession> pending_;
    uint64_t nextId_ = 1;
    std::vector<std::string> attached_;
};

template<class T>
void exportStyle(Lattice::ObjectBuild<T>& terminal) {
    auto& style = terminal->style();
    terminal.param("prompt", style.prompt);
    terminal.param("prompt_color", style.promptColor);
    terminal.param("path_color", style.pathColor);
}

auto composeAttached(Lattice::NodeBuild& node) {
    auto keys = node.require<Console::KeyBindings>("keys");
    auto attach = node.require<AttachHost>("attach");
    auto terminal = node.construct<Console::StreamTerminal, Console::Terminal>(keys, attach->takePending());
    exportStyle(terminal);
    terminal.param("logs", &Console::StreamTerminal::receiveLogs)
        .setter([](Console::StreamTerminal& self, const bool& value) {
            self.setReceiveLogs(value);
            return Lattice::ParamResult{};
        });
    return terminal;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<Console::Terminal, composeAttached>("Attached"); }

extern "C" void compose(Lattice::NodeBuild root) {
    auto io = root.mount<Lattice::DocumentIO>();
    auto keys = root.emplace<Console::KeyBindings>("keys");
    keys.table("binds")
        .rows(&Console::KeyBindings::count)
        .stamp(&Console::KeyBindings::stamp)
        .findRow(&Console::KeyBindings::findRow)
        .column("verb", &Console::KeyBindings::verb)
        .column("triggers", &Console::KeyBindings::triggers)
        .write(&Console::KeyBindings::setTriggers);
    keys.action("edit", &Console::KeyBindings::edit, {"verb", "triggers"});
    auto bindsVariants = root.emplace<Lattice::FileVariants>(
        "binds", std::vector<std::string>{".toml", ".yaml", ".yml", ".json"},
        [target = keys.get(), files = io.get()](const std::filesystem::path& file) {
            return target->loadPreset(*files, file);
        },
        Lattice::FileVariants::Editing{[target = keys.get()] { return target->capture(); },
                                       [target = keys.get()] { return target->changes(); }});
    Lattice::exportFileVariants(bindsVariants);

    auto local = root.emplace<Console::LocalTerminal, Console::Terminal>("local", keys);
    exportStyle(local);

    // Shared: Nodes finds it for `session` and builds the terminals of sessions other nodes open here.
    auto cli = root.construct<Console::CLI>(root.exports(), root.tree(), root.statuses(), root.id()).share();
    cli.service(&Console::CLI::run, &Console::CLI::requestStop);
    cli.onMaintain(&Console::CLI::processCommands);

    auto attach =
        root.emplace<AttachHost>("attach", *cli, root.collection<Console::Terminal>(), root.statuses(), root.id());
    attach.onMaintain(&AttachHost::maintain);

    // Colors of its marks in the shared text theme (its markup names them); the palette's by default: config/cli.toml.
    auto& theme = Lattice::TextTheme::system();
    cli.param("param_color", theme.style(theme.find("param")));
    cli.param("action_color", theme.style(theme.find("action")));
    root.param("socket", [ptr = attach.get()] { return ptr->address(); });

    cli.action("ls", &Console::CLI::showList).global();
    cli.action("help", &Console::CLI::showHelp).global();
    cli.action("cd", &Console::CLI::changeDirectory, {"path"}).global();
    cli.action("tree", &Console::CLI::showTree, {"pattern"}).global();
    cli.action("exports", &Console::CLI::showExports, {"pattern"}).global();
    cli.action("logo", &Console::CLI::showLogo).global();
    cli.action("sysinfo", &Console::CLI::showSystemInfo).global();
}

// CLI serves the terminals currently below its branch.
extern "C" void configure(Lattice::NodeConfigure root) {
    root.self<Console::CLI>()->setTerminals(root.children<Console::Terminal>());
}
