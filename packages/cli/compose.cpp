#include <format>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <cli/AttachServer.hpp>
#include <cli/CLI.hpp>
#include <cli/LocalTerminal.hpp>
#include <lattice-tools/TextTheme.hpp>
#include <stdio/FileVariants.hpp>
#include <stdio/IOSubsystem.hpp>

namespace {

class AttachHost final {
public:
    AttachHost(Lattice::NodeSystem& runtime, Lattice::NodeId cliId, Lattice::StatusView statuses)
        : runtime_(runtime), cliId_(cliId), statuses_(statuses) {}

    const std::string& address() const noexcept { return server_.address(); }

    std::optional<Console::AttachServer::PendingSession> takePending() { return std::exchange(pending_, std::nullopt); }

    void maintain() {
        const auto cliType = runtime_.blueprints.find<Console::CLI>();
        auto* cli = cliType != Lattice::InvalidBlueprintId
                        ? static_cast<Console::CLI*>(runtime_.factory.resolve(cliId_, cliType))
                        : nullptr;
        if (!cli) return;

        const auto status = statuses_.status(cliId_);
        const bool isHost = status && status->detail == "host";
        cli->setStayOpen(!isHost);

        server_.poll();
        const auto impl = runtime_.blueprints.find("CLI::Attached");
        if (impl != Lattice::InvalidBlueprintId) {
            while (auto next = server_.takePending()) {
                pending_ = std::move(*next);
                const std::string name = std::format("session-{}", nextId_++);
                try {
                    attached_.push_back(runtime_.builder.add(cliId_, impl, name));
                } catch (...) { pending_.reset(); }
            }
        }

        const auto streamType = runtime_.blueprints.find<Console::StreamTerminal>();
        if (streamType == Lattice::InvalidBlueprintId) return;
        std::erase_if(attached_, [&](Lattice::NodeId id) {
            const auto* node = runtime_.registry.get(id);
            if (!node || node->state != Lattice::NodeState::Active) return !node;
            auto* stream = static_cast<Console::StreamTerminal*>(runtime_.factory.resolve(id, streamType));
            if (!stream || stream->done()) {
                runtime_.builder.del(cliId_, id);
                return true;
            }
            return false;
        });
    }

private:
    Lattice::NodeSystem& runtime_;
    Lattice::NodeId cliId_;
    Lattice::StatusView statuses_;
    Console::AttachServer server_;
    std::optional<Console::AttachServer::PendingSession> pending_;
    uint64_t nextId_ = 1;
    std::vector<Lattice::NodeId> attached_;
};

template<class T>
void exportStyle(Lattice::ObjectBuild<T>& terminal) {
    auto& style = terminal->style();
    terminal.param("prompt", style.prompt);
    terminal.param("prompt_color", style.promptColor);
    terminal.param("path_color", style.pathColor);
}

auto composeAttached(NodeBuild& node) {
    auto owner = node.owner<Console::CLI>();
    auto* runtime = owner.runtime();
    NodeBuild parent{owner.id(), *runtime};
    auto keys = parent.require<Console::KeyBindings>("keys");
    auto attach = parent.require<AttachHost>("attach");
    auto terminal = node.construct<Console::StreamTerminal, Console::Terminal>(keys, attach->takePending());
    exportStyle(terminal);
    runtime->exports.accessor<bool>(
        node.id(), "logs", [ptr = terminal.get()] { return ptr->receiveLogs(); },
        [ptr = terminal.get()](bool value) {
            ptr->setReceiveLogs(value);
            return Lattice::ParamResult{};
        });
    return terminal;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Console::Terminal, composeAttached>("Attached"),
};

}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "CLI",
    .name = "Command-Line Interface",
    .description = "Interactive runtime console for tree navigation, parameters, actions, and remote sessions",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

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

    auto attach = root.emplace<AttachHost>("attach", *keys.runtime(), root.id(), root.statuses());
    attach.onMaintain(&AttachHost::maintain);

    // Shared: Nodes finds it for `session` and builds the terminals of sessions other nodes open here.
    auto cli = root.constructShared<Console::CLI>(root.exports(), root.tree(), root.statuses(), root.id());

    // Colors of its marks in the shared text theme (its markup names them); the palette's by default: config/cli.toml.
    auto& theme = Lattice::TextTheme::system();
    cli.param("param_color", theme.style(theme.find("param")));
    cli.param("action_color", theme.style(theme.find("action")));
    cli.runtime()->exports.accessor<std::string>(
        root.id(), "socket", [ptr = attach.get()] { return ptr->address(); },
        [](const std::string&) { return Lattice::reject(Lattice::ParamError::Invalid, "socket is read-only"); });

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
