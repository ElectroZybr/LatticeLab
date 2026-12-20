#include <lattice-test/Tests.hpp>
#include <async/Job.hpp>
// CLI over a plain Context runtime with scripted terminals; no package loading.
#include <thread>
#include <atomic>
#include <deque>
#include <chrono>
#include <format>
#include <iostream>
#include <regex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageHost.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <filesystem>
#include <fstream>

#include <lattice-logger/Logger.hpp>
#include <cli/AttachProtocol.hpp>
#include <cli/AttachServer.hpp>
#include <cli/CLI.hpp>
#include <cli/Command.hpp>
#include <cli/Filter.hpp>
#include <cli/ValueParser.hpp>
#include <cli/platform/Attach.hpp>

using namespace Lattice;
static_assert(!std::is_base_of_v<ServiceAPI, Console::CLI>);

namespace {

class ScriptTerminal final : public Console::Terminal {
public:
    std::deque<std::string> lines;
    std::atomic<bool> keepOpen{false};
    std::string output;
    std::string path;
    std::thread::id wroteOn;
    bool menus = false; // pick from menus like a person would
    size_t pick = 0;
    std::vector<Menu> opened;

protected:
    bool onMenu(const Menu& menu) override {
        if (!menus) return false;
        opened.push_back(menu);
        lines.push_front(menu.command + " " + menu.options[pick]);
        return true;
    }
    void onAttach() override {}
    void onDetach() override {}
    Input onPoll() override {
        if (lines.empty()) return {.closed = !keepOpen};
        Input input{.line = lines.front()};
        lines.pop_front();
        return input;
    }
    void onWrite(std::string_view text) override {
        wroteOn = std::this_thread::get_id();
        output += text;
    }
    void onPathChanged(std::string value) override { path = std::move(value); }
};

struct PathComponent {};

TEST(CLI_parsesArguments, Lattice::Fixture) {
    const auto parsed = Console::parseArguments("one \"two words\" three\\ four");
    REQUIRE((parsed && parsed->size() == 3), "argument count");
    REQUIRE(((*parsed)[0] == "one" && (*parsed)[1] == "two words" && (*parsed)[2] == "three four"), "arguments");
    REQUIRE((!Console::parseArguments("\"unfinished").has_value()), "unfinished quote");
}

TEST(CLI_splitsChains, Lattice::Fixture) {
    const auto links = Console::splitChain("a 1; b \"x;y\" && c 'p&&q' \\; d;");
    REQUIRE((links.size() == 4), "link count");
    REQUIRE((links[0].command == "a 1" && !links[0].afterSuccess), "first link");
    REQUIRE((links[1].command == "b \"x;y\"" && !links[1].afterSuccess), "quoted separator");
    REQUIRE((links[2].command == "c 'p&&q' \\; d" && links[2].afterSuccess), "&& and escaped separator");
    REQUIRE((links[3].command.empty()), "trailing separator");
}

TEST(CLI_filtersOutput, Lattice::Fixture) {
    const auto pipeline = Console::splitPipeline("tree | grep 'a|b' | head 2");
    REQUIRE((pipeline.command == "tree" && pipeline.filters.size() == 2 && pipeline.filters[0] == "grep 'a|b'"),
            "quoted bar is no pipe");

    const std::string output = "\033[31mDt\033[0m = 1\nshape = box\nmode = fast";
    REQUIRE((Console::applyFilter("grep dt", output) == "\033[31mDt\033[0m = 1\n"), "match without colors, keep them");
    REQUIRE((Console::applyFilter("grep -v dt", output) == "shape = box\nmode = fast"), "inverted");
    REQUIRE((Console::applyFilter("grep 31m", output) == ""), "escape codes are not text");
    REQUIRE((Console::applyFilter("tail 1", output) == "mode = fast"), "tail");
    REQUIRE((Console::applyFilter("head 9", output) == output), "head beyond the end");
    REQUIRE((Console::applyFilter("count", output) == "3\n"), "count");
    REQUIRE((!Console::applyFilter("sort", output) && !Console::applyFilter("head x", output)), "wrong filters");
}

TEST(CLI_resolvesTreePaths, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto folder = root.branch("folder");
        auto component = folder.emplace<PathComponent>("one");
        const TreeView tree = root.tree();
        const NodeId folderId = folder.id();
        REQUIRE((Console::resolveTreePath(tree, rootId, "folder") == folderId), "child path");
        REQUIRE((Console::resolveTreePath(tree, folderId, "PathComponent:one") == component.id()), "typed name");
        REQUIRE((Console::resolveTreePath(tree, component.id(), "..") == folderId), "parent");
        REQUIRE((Console::resolveTreePath(tree, component.id(), "/") == rootId), "root");
        REQUIRE((Console::resolveTreePath(tree, component.id(), "Root/folder") == folderId), "absolute");
        REQUIRE((Console::resolveTreePath(tree, rootId, "missing") == InvalidNodeId), "missing");
        REQUIRE((Console::resolveTreePath(tree, rootId, std::format("#{}", component.id())) == component.id()),
                "node id");
        REQUIRE((Console::resolveTreePath(tree, rootId, "#999999") == InvalidNodeId), "missing node id");
        REQUIRE(
            (Console::resolveTreePath(tree, rootId, std::format("#{}/PathComponent:one", folderId)) == component.id()),
            "node id is a segment like a name");
        REQUIRE((Console::resolveTreePath(tree, component.id(), std::format("../#{}/..", component.id())) == folderId),
                "node id inside a path");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_servesScriptedTerminal, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        root.branch("folder");
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"cd folder", "ls", "nope", "cd missing"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli.action("ls", &Console::CLI::showList).global();
        cli.action("cd", &Console::CLI::changeDirectory, {"path"}).global();
        REQUIRE((!terminal->path.empty()), "initial path is set");

        cli->theme().style(cli->theme().find("err")) = TextStyle::rgb(0x336688);
        int idles = 0;
        cli->run([&] {
            ++idles;
            cli->processCommands();
        });
        REQUIRE((idles > 0), "idle is called while serving");
        REQUIRE((terminal->current() != rootId && terminal->path.find("folder") != std::string::npos),
                "cd moved terminal");
        REQUIRE((terminal->output.find("Unknown command 'nope'") != std::string::npos), "unknown command reported");
        REQUIRE((terminal->output.find("38;2;51;102;136m") != std::string::npos),
                "CLI errors must use the configured err style");
        REQUIRE((!terminal->attached()), "closed terminal detached");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}
TEST(CLI_terminalsChangeWhileServing, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto first = root.emplace<ScriptTerminal, Console::Terminal>("first");
        auto second = root.emplace<ScriptTerminal, Console::Terminal>("second");
        first->keepOpen = true;
        second->keepOpen = true;
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({first.get()});
        std::thread worker([&] { cli->run([] {}); });
        while (!first->attached()) std::this_thread::yield();

        cli->setTerminals({first.get(), second.get()});
        for (int i = 0; i < 1000 && !second->attached(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE((second->attached() && !second->path.empty()), "added terminal attaches at the root");
        cli->setTerminals({second.get()});
        REQUIRE((!first->attached()), "removed terminal is detached and no longer served");

        second->keepOpen = false;
        for (int i = 0; i < 1000 && second->attached(); ++i) {
            cli->processCommands();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        cli->requestStop();
        worker.join();
        REQUIRE((!second->attached()), "closed terminal detached");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_explicitAssignmentsAndReset, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    int gain = 1, sets = 0, resets = 0;
    {
        NodeBuild root{rootId, runtime.nodes};
        const auto id = root.param("gain", gain);
        const auto observer = runtime.nodes.exports.observeParameters([&](ExportId target, ParamChange change) {
            REQUIRE((target == id), "assignment identity");
            if (change == ParamChange::Set) ++sets;
            if (change == ParamChange::Reset) ++resets;
        });
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"gain 4", "reset gain"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });
        REQUIRE((gain == 4 && sets == 1 && resets == 1), "CLI records edits and reset without rewriting state");
        runtime.nodes.exports.unobserveParameters(observer);
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

struct Gain { int value = 1; };

TEST(CLI_assignsByExportIdWithoutContext, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        NodeBuild root{rootId, runtime.nodes};
        auto first = root.emplace<Gain>("first");
        auto second = root.emplace<Gain>("second");
        first.param("gain", &Gain::value);
        const ExportId id = second.param("gain", &Gain::value);
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"gain 5", std::format("#{} 7", id)};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });
        REQUIRE((first->value == 1 && second->value == 7), "an export id selects its owner without Context");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_chainsCommandsAndAddressesByIdOrName, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        NodeBuild root{rootId, runtime.nodes};
        auto first = root.emplace<Gain>("first");
        auto second = root.emplace<Gain>("second");
        first.param("gain", &Gain::value);
        const ExportId id = second.param("gain", &Gain::value);
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {std::format("Gain:first/gain 2; #{}/gain 3", first.id()),
                           std::format("missing && #{} 9; Gain:second/#{} 4", id, id), "nope; cd Gain:second && cd .."};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli.action("cd", &Console::CLI::changeDirectory, {"path"}).global();
        cli->run([&] { cli->processCommands(); });
        REQUIRE((first->value == 3), "a node path by name and by id address the same param");
        REQUIRE((second->value == 4), "&& skips after a failure, ; continues");
        REQUIRE((terminal->current() == rootId), "commands of a chain share navigation");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_findsInTreeAndExports, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        NodeBuild root{rootId, runtime.nodes};
        auto deep = root.branch("outer").branch("inner").emplace<Gain>("needle");
        deep.param("gain", &Gain::value);
        root.emplace<Gain>("hay").param("level", &Gain::value);
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"tree NEEDLE", "exports lev", "tree | grep hay | count; nope | grep x && tree"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli.action("tree", &Console::CLI::showTree, {"pattern"}).global();
        cli.action("exports", &Console::CLI::showExports, {"pattern"}).global();
        cli->run([&] { cli->processCommands(); });
        const auto& out = terminal->output;
        const size_t exportsAt = out.find("Root", out.find("Root") + 1);
        REQUIRE((out.find("inner") < exportsAt && out.find("needle") < exportsAt), "tree keeps the path to a match");
        REQUIRE((out.find("hay") > exportsAt), "tree leaves out other nodes");
        REQUIRE((out.find("level") > exportsAt && out.find("gain") == std::string::npos),
                "exports keep matching names");
        REQUIRE((out.find("\n1\n") != std::string::npos), "grep and count over a command's output");
        REQUIRE((out.rfind("outer") < exportsAt), "&& after a failed pipe is skipped");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

struct Vessel {
    float dt = 0.01f;
    std::string shape = "sphere";
    std::string mode = "fast";

    ParamResult setShape(const std::string& text) {
        if (const auto at = text.find('?'); at != std::string::npos)
            return reject(ParamError::Invalid, "unexpected '?'", at, at + 1, {"sphere", "box"});
        shape = text;
        return {};
    }
};

TEST(CLI_helpNamesActionArguments, Lattice::Fixture) {
    REQUIRE((Console::argumentUsage(std::vector<std::string>{"type", "name"}, 1) == "<type> <?name>"),
            "names, optional ones marked");
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{rootId, runtime.nodes};
    // `err` is a style of the theme: the name must stay text.
    root.action("move", [](std::string, std::optional<int64_t>) {}, {"err", "by"});
    Console::CLI cli{root.exports(), root.tree(), root.statuses(), rootId};
    ActionContext context{rootId};
    cli.showHelp(context);
    const auto output =
        std::regex_replace(std::get<Value>(context.output().front()).toString(), std::regex("\033\\[[0-9;]*m"), "");
    REQUIRE((output.find("move <err> <?by>") != std::string::npos), "help shows argument names, not types");
}

TEST(CLI_helpShowsAmbiguousExports, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{rootId, runtime.nodes};
    // Two nodes export the global `mark`: the name has no single owner.
    root.branch("a").action("mark", [] {}).global();
    root.branch("b").action("mark", [] {}).global();
    Console::CLI cli{root.exports(), root.tree(), root.statuses(), rootId};
    ActionContext context{rootId};
    cli.showHelp(context);
    const auto& output = std::get<Value>(context.output().front()).toString();
    REQUIRE((output.find("ambiguous") != std::string::npos), "the ambiguous name is listed, not an error");
}

TEST(CLI_helpHidesAmbiguousObjectsWithoutChoice, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{rootId, runtime.nodes};
    root.branch("a").emplace<Vessel>("vessel").share(); // shared: candidates of the root, no choice there
    root.branch("b").emplace<Vessel>("vessel").share();
    Console::CLI cli{root.exports(), root.tree(), root.statuses(), rootId};
    ActionContext context{rootId};
    cli.showHelp(context);
    REQUIRE((std::get<Value>(context.output().front()).toString().find("ambiguous") == std::string::npos),
            "an ambiguous role of objects nobody chooses here is not listed");
}

TEST(CLI_showsAmbiguousRoleOnItsChoice, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{rootId, runtime.nodes};
    auto pool = root.branch("pool");
    pool.emplace<Vessel>("a"); // two candidates of one role: the pool gets a choice param
    pool.emplace<Vessel>("b");
    Console::CLI cli{root.exports(), root.tree(), root.statuses(), pool.id()};
    const auto plain = [](ActionContext& context) {
        return std::regex_replace(std::get<Value>(context.output().front()).toString(), std::regex("\033\\[[0-9;]*m"),
                                  "");
    };
    ActionContext help{pool.id()}, exports{rootId};
    cli.showHelp(help);
    cli.showExports(exports, std::nullopt);
    for (const auto& output : {plain(help), plain(exports)})
        REQUIRE((output.find("@ vessel = ambiguous ∈ {a, b}") != std::string::npos &&
                 output.find("ambiguous:") == std::string::npos),
                "help and exports show the ambiguous role on its choice param, in one line");
}

TEST(CLI_completesFromTreeAndExports, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        NodeBuild root{rootId, runtime.nodes};
        auto vessel = root.branch("outer").emplace<Vessel>("vessel");
        vessel.param("mode", &Vessel::mode).choices({"fast", "exact"});
        vessel.param("shape", &Vessel::shape);
        root.action("mark", [] {}).global();
        Console::CommandDispatcher commands;
        commands.setExports(root.exports());
        commands.setTree(root.tree());
        using Lines = std::vector<std::string>;
        const auto complete = [&](std::string_view text) { return commands.complete(rootId, text); };
        REQUIRE((complete("ma") == Lines{"mark"}), "a global action by its start");
        REQUIRE((complete("ou") == Lines{"outer/"}), "a node as a path");
        REQUIRE((complete("outer/") == Lines{"outer/Vessel:vessel/", "outer/mark"}), "children and exports there");
        REQUIRE((complete("outer/Vessel:vessel/m") == Lines{"outer/Vessel:vessel/mark", "outer/Vessel:vessel/mode"}),
                "exports visible from the node");
        REQUIRE((complete("cd o") == Lines{"cd outer/"}), "cd takes paths only");
        REQUIRE((complete("outer/Vessel:vessel/mode e") == Lines{"outer/Vessel:vessel/mode exact"}), "choices");
        REQUIRE((complete("mark; tree | gr") == Lines{"mark; tree | grep"}), "filters after a bar");
        REQUIRE((complete("mark") == Lines{} && complete("nope x") == Lines{}), "nothing to add");
        REQUIRE((complete("outer/v") == Lines{"outer/Vessel:vessel/"} && complete("MA") == Lines{"mark"}),
                "any case matches; the line takes the name's case");
        REQUIRE((complete("outer/Vessel:vessel/mode E") == Lines{"outer/Vessel:vessel/mode exact"}),
                "choices in any case");
        REQUIRE((runtime.nodes.context.findRole("nope") == InvalidRoleId), "unknown words register no roles");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_showsRefusalsAndRules, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        NodeBuild root{rootId, runtime.nodes};
        auto vessel = root.emplace<Vessel>("vessel");
        const ExportId dt = vessel.param("dt", &Vessel::dt).range(1e-6f, 0.1f);
        const ExportId shape = vessel.param("shape", &Vessel::shape).setter(&Vessel::setShape);
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {std::format("#{} 5", dt), std::format("#{} box(?)", shape), std::format("#{} 0.05", dt),
                           "exports"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli.action("exports", &Console::CLI::showExports, {"pattern"}).global();
        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });
        const auto& out = terminal->output;
        REQUIRE((vessel->dt == 0.05f && vessel->shape == "sphere"), "refused writes leave the fields");
        REQUIRE((out.find("Cannot set 'dt': 5 is outside") != std::string::npos), "range refusal message");
        REQUIRE((out.find("Cannot set 'shape': unexpected '?'") != std::string::npos), "setter refusal message");
        REQUIRE((out.find("^") != std::string::npos), "the part at fault is marked");
        REQUIRE((out.find("sphere, box") != std::string::npos), "what was expected");
        REQUIRE((out.find("[1e-06..0.1]") != std::string::npos), "rules in the exports listing");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

struct Backend {
    virtual ~Backend() = default;
    virtual int kind() const = 0;
};

struct SlowBackend final : Backend {
    int kind() const override { return 1; }
};

struct FastBackend final : Backend {
    int kind() const override { return 2; }
};

auto composeSlow(NodeBuild& slot) { return slot.construct<SlowBackend, Backend>(); }
auto composeFast(NodeBuild& slot) { return slot.construct<FastBackend, Backend>(); }
struct BackendUser { Backend* backend = nullptr; };

void composePendingRun(Lattice::NodeBuild root) {
    root.addSlot<Backend>("backend");
    root.emplace<BackendUser>("user");
}

void configurePendingRun(Lattice::NodeConfigure root) {
    if (auto* user = root.find<BackendUser>("user")) user->backend = root.find<Backend>("backend");
}

TEST(CLI_makesPendingChoices, Lattice::Fixture) {
    Context runtime;
    const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    runtime.blueprints.addImplementation(implementation<Backend, composeSlow>("Slow"), "Test");
    runtime.blueprints.addImplementation(implementation<Backend, composeFast>("Fast"), "Test");
    const auto branch = runtime.nodes.builder.add(
        rootId, runtime.blueprints.addComposition("PendingRun", composePendingRun, configurePendingRun), "pending");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        const auto choice = root.exports().find(branch, "backend");
        REQUIRE(choice != InvalidExportId, "slot exposes choice param");
        terminal->lines = {std::format("#{} Fast", choice)};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });
        runtime.nodes.ops.maintain();
        auto* user = Lattice::NodeBuild{branch, runtime.nodes}.require<BackendUser>("user").get();
        REQUIRE((user && user->backend && user->backend->kind() == 2),
                "the CLI choice filled the slot and configured the branch");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_picksChoicesFromAMenu, Lattice::Fixture) {
    for (const bool menus : {true, false}) {
        Context runtime;
        const auto rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
        {
            NodeBuild root{rootId, runtime.nodes};
            auto vessel = root.emplace<Vessel>("vessel");
            const ExportId mode = vessel.param("mode", &Vessel::mode).choices({"fast", "exact"});
            auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
            terminal->menus = menus;
            terminal->pick = 1;
            terminal->lines = {std::format("#{}", mode)};
            auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
            cli->setTerminals({terminal.get()});
            cli->run([&] { cli->processCommands(); });
            if (menus) {
                REQUIRE((terminal->opened.size() == 1 && terminal->opened.front().selected == 0),
                        "a choice opens a menu at its value");
                REQUIRE((vessel->mode == "exact"), "the picked option is applied as a typed line");
            } else {
                REQUIRE((vessel->mode == "fast"), "no menu, no change");
                REQUIRE((terminal->output.find("∈ {fast, exact}") != std::string::npos),
                        "a terminal without menus lists the options");
            }
        }
        runtime.nodes.ops.destroyBranch(rootId);
    }
}

struct RunningCLI {
    Console::CLI& cli;
    std::thread thread;
    explicit RunningCLI(Console::CLI& cli) : cli(cli), thread([&cli] { cli.run([] {}); }) {}
    ~RunningCLI() {
        cli.requestStop();
        thread.join();
    }
};

template<class Predicate>
void waitFor(Predicate done, const char* message) {
    for (int i = 0; i < 2000; ++i) {
        if (done()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error(message);
}

TEST(CLI_commandsRunOnHostAndSurviveErrors, Lattice::Fixture) {
    Context runtime;
    const auto id = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{id, runtime.nodes};
    root.branch("folder");
    auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
    terminal->lines = {"cd folder", "fail", "mark"};
    auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
    cli->setTerminals({terminal.get()});
    cli.onMaintain(&Console::CLI::processCommands);
    cli.action("cd", &Console::CLI::changeDirectory, {"path"}).global();
    const auto host = std::this_thread::get_id();
    std::thread::id executed;
    root.action("fail", [] { throw std::runtime_error("expected failure"); }).global();
    root.action("mark", [&] { executed = std::this_thread::get_id(); }).global();
    {
        RunningCLI worker{*cli};
        waitFor([&] { return terminal->attached(); }, "terminal did not attach");
        std::this_thread::sleep_for(std::chrono::milliseconds(70));
        REQUIRE((executed == std::thread::id{}), "worker must not execute commands without a host checkpoint");
        waitFor(
            [&] {
                runtime.nodes.ops.maintain();
                return executed == host && !terminal->attached();
            },
            "host did not execute queued commands or drain EOF");
    }
    REQUIRE((terminal->path.find("folder") != std::string::npos), "navigation replies preserve command order");
    REQUIRE((terminal->output.find("expected failure") != std::string::npos), "action exception returned to terminal");
    REQUIRE((terminal->wroteOn != host), "physical output belongs to the I/O thread");
    runtime.nodes.ops.destroyBranch(id);
}

TEST(CLI_removingTerminalCancelsRequestsAndStopDoesNotWait, Lattice::Fixture) {
    Context runtime;
    const auto id = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild root{id, runtime.nodes};
    int calls = 0;
    root.action("mark", [&] { ++calls; }).global();
    auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
    terminal->lines = {"mark"};
    terminal->keepOpen = true;
    auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
    cli->setTerminals({terminal.get()});
    cli.onMaintain(&Console::CLI::processCommands);
    {
        RunningCLI worker{*cli};
        waitFor([&] { return terminal->attached(); }, "terminal did not attach");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        cli->setTerminals({});
        runtime.nodes.ops.destroyBranch(terminal.id());
        runtime.nodes.ops.maintain();
        REQUIRE((calls == 0), "requests of a removed terminal must not execute");
    }
    runtime.nodes.ops.destroyBranch(id);

    Context secondRuntime;
    const auto secondId = secondRuntime.nodes.factory.folder(InvalidNodeId, "Root");
    NodeBuild secondRoot{secondId, secondRuntime.nodes};
    auto second = secondRoot.emplace<ScriptTerminal, Console::Terminal>("script");
    second->lines = {"mark"};
    second->keepOpen = true;
    auto secondCLI = secondRoot.emplace<Console::CLI>("cli", secondRoot.exports(), secondRoot.tree(),
                                                      secondRoot.statuses(), secondId);
    secondCLI->setTerminals({second.get()});
    {
        RunningCLI worker{*secondCLI};
        waitFor([&] { return second->attached(); }, "terminal did not attach");
        // No host pumping: requestStop and join must still finish.
    }
    secondRuntime.nodes.ops.destroyBranch(secondId);
}

}

namespace {
// Another CLI as the session sees it: what was typed there, what it shows back.
class ScriptRemotes final : public Console::Remotes {
public:
    std::vector<std::string> opened;
    std::vector<Console::Terminal::Input> inputs;
    std::deque<Console::RemoteOutput> shows;

    uint64_t open(std::string_view name) override {
        if (name != "beta") throw Exception<ScriptRemotes>("No node '{}'", name);
        opened.emplace_back(name);
        return opened.size();
    }
    void input(uint64_t, Console::Terminal::Input input) override { inputs.push_back(std::move(input)); }
    std::vector<Console::RemoteOutput> poll(uint64_t) override {
        std::vector<Console::RemoteOutput> result(shows.begin(), shows.end());
        shows.clear();
        return result;
    }
};

size_t closes(const ScriptRemotes& remotes) {
    return std::ranges::count_if(remotes.inputs, [](const auto& input) { return input.closed; });
}
}

// Lines go there until `exit`; the end of input ends the session there too; nothing stays open.
TEST(CLI_forwardsSessionUntilExit, Lattice::Fixture) {
    for (const bool exits : {true, false}) {
        Context runtime;
        const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
        {
            Lattice::NodeBuild root{rootId, runtime.nodes};
            auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
            terminal->lines = {"session nobody", "session beta", "ls"};
            if (exits) terminal->lines.push_back("exit");
            auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
            ScriptRemotes remotes;
            remotes.shows.push_back({.kind = Console::RemoteOutput::Kind::Path, .text = "/Nodes"});
            cli->setTerminals({terminal.get()});
            root.action("session",
                        [&](ActionContext& context, std::string node) { cli->openSession(context, remotes, node); },
                        {"node"})
                .global();
            cli->run([&] { cli->processCommands(); });

            REQUIRE((terminal->output.find("No node 'nobody'") != std::string::npos), "an unknown node is named");
            REQUIRE((remotes.opened == std::vector<std::string>{"beta"}));
            REQUIRE((!remotes.inputs.empty() && remotes.inputs.front().line == "ls"), "the line went there");
            REQUIRE((closes(remotes) == 1), "the session there ends once");
            REQUIRE((terminal->output.find("back on this node") != std::string::npos));
            REQUIRE((!terminal->attached()), "the terminal detaches after its session");
        }
        runtime.nodes.ops.destroyBranch(rootId);
    }
}

// `session` outside a terminal opens nothing; a second session in one line ends the first.
TEST(CLI_sessionOpensOnlyForATerminal, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"session beta; session beta", "exit"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        ScriptRemotes remotes;
        root.action("session",
                    [&](ActionContext& context, std::string node) { cli->openSession(context, remotes, node); },
                    {"node"})
            .global();
        ActionContext context{rootId};
        bool refused = false;
        try {
            cli->openSession(context, remotes, "beta");
        } catch (const ExceptionBase&) { refused = true; }
        REQUIRE((refused && remotes.opened.empty()), "no terminal, no session");

        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });
        REQUIRE((remotes.opened.size() == 2 && closes(remotes) == 2), "both sessions there ended");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

namespace {
struct Work final : Async::ProgressAPI {
    std::atomic<uint64_t> done{0};
    Async::Progress progress() const override { return {.phase = "work", .done = done, .total = 5, .unit = "items"}; }
};
struct Starter { Async::Job job; };
}

// `--watch` follows the job the action started, not the node: to its end, then its last line.
TEST(CLI_watchesTheJobAnActionStarted, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto work = std::make_shared<Work>();
        Async::CompletionSource finished;
        auto starter = root.emplace<Starter>("starter", Starter{Async::Job{finished.completion(), work}});
        starter.action("start", [](Starter& self, ActionContext& context) { context.present(self.job); });
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"Starter:starter/start --watch", "ls --watch"};
        terminal->keepOpen = true;
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli.action("ls", &Console::CLI::showList).global();
        const auto started = std::chrono::steady_clock::now();
        cli->run([&] {
            cli->processCommands();
            const auto elapsed = std::chrono::steady_clock::now() - started;
            if (elapsed > std::chrono::milliseconds(300) &&
                finished.completion().status() == Async::Completion::Status::Pending) {
                work->done = 5;
                finished.succeed();
            }
            if (terminal->output.find("5/5") != std::string::npos || elapsed > std::chrono::seconds(5))
                terminal->keepOpen = false;
        });
        REQUIRE((terminal->output.find("5/5") != std::string::npos), "the last line of the finished job");
        REQUIRE((terminal->output.find("Nothing to watch") != std::string::npos), "a command without a job");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_formatsPackageListAndInfo, Lattice::Fixture) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() / ("cli_pkg_fmt_" + std::to_string(stamp));
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } cleanup{dir};

    std::filesystem::create_directories(dir / "Alpha");
    std::ofstream(dir / "Alpha" / "package.toml") << "id = \"Alpha\"\nname = \"Alpha Pack\"\nversion = \"1.2.0\"\n";
    std::filesystem::create_directories(dir / "Beta");
    std::ofstream(dir / "Beta" / "package.toml") << "id = \"Beta\"\n"
                                                 << "description = \"Beta extension pack\"\n"
                                                 << "author = \"ElectroZybr\"\n"
                                                 << "license = \"MIT\"\n"
                                                 << "homepage = \"https://latticelab.dev\"\n"
                                                 << "version = \"0.3.0\"\n"
                                                 << "[dependencies]\nAlpha = \">=1.0.0 <2.0.0\"\n";

    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    DLLoader dlLoader;
    PackageManager packages(runtime.nodes, dlLoader);
    packages.scanDirectory(dir);
    packages.checkCandidates();
    packages.loadCandidates();
    {
        PackageHost host(runtime.nodes, packages, rootId);
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto terminal = root.emplace<ScriptTerminal, Console::Terminal>("script");
        terminal->lines = {"/Packages/list", "/Packages/info Beta", "/Packages/list | grep Alpha"};
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli->setTerminals({terminal.get()});
        cli->run([&] { cli->processCommands(); });

        const std::string plain = std::regex_replace(terminal->output, std::regex("\033\\[[0-9;]*m"), "");
        REQUIRE((plain.find("Package") != std::string::npos && plain.find("Version") != std::string::npos &&
                 plain.find("Author") != std::string::npos && plain.find("License") != std::string::npos),
                "list must render a table header with author and license");
        REQUIRE((plain.find("Alpha") != std::string::npos && plain.find("1.2.0") != std::string::npos),
                "list must show package id and version");
        REQUIRE((plain.find("● loaded") != std::string::npos), "list must show formatted status dot");
        REQUIRE((plain.find("Dependencies:") != std::string::npos && plain.find(">=1.0.0 <2.0.0") != std::string::npos),
                "info must render dependency version range without breaking markup");
        REQUIRE((plain.find("Beta extension pack") != std::string::npos &&
                 plain.find("ElectroZybr") != std::string::npos && plain.find("MIT") != std::string::npos &&
                 plain.find("https://latticelab.dev") != std::string::npos),
                "info must show description, author, license and homepage");
        REQUIRE((plain.find("data-only") != std::string::npos), "info must describe package kind");
        REQUIRE((plain.find("hasComposition") == std::string::npos), "raw object keys must not leak to terminal");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_attachServerServesIndependentClients, Lattice::Fixture) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const std::string addr = Console::Platform::defaultSocketAddress() + "-" + std::to_string(stamp);
#else
    const std::string addr = (std::filesystem::path(Console::Platform::socketDirectory()) /
                              ("latticelab-cli-test-" + std::to_string(stamp) + ".sock"))
                                 .string();
#endif

    Console::AttachServer server(addr, false);
    REQUIRE(server.listening());

    auto c1 = Console::Platform::connectAttach(addr);
    auto c2 = Console::Platform::connectAttach(addr);
    REQUIRE((c1 && c1->valid() && c2 && c2->valid()));

    REQUIRE(c1->writeAll(Console::Attach::encodeHello({"folder", true, 80, 24})));
    REQUIRE(c2->writeAll(Console::Attach::encodeHello({"", false, 80, 24})));
    c1->flush();
    c2->flush();

    std::vector<Console::AttachServer::PendingSession> accepted;
    waitFor(
        [&] {
            server.poll();
            while (auto next = server.takePending()) accepted.push_back(std::move(*next));
            return accepted.size() == 2;
        },
        "attach server did not accept both clients");

    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto folder = root.branch("folder");
        auto keys = root.emplace<Console::KeyBindings, Lattice::Table>("keys");
        auto t1 = root.emplace<Console::StreamTerminal, Console::Terminal>("s1", keys, std::move(accepted[0]));
        auto t2 = root.emplace<Console::StreamTerminal, Console::Terminal>("s2", keys, std::move(accepted[1]));
        auto cli = root.emplace<Console::CLI>("cli", root.exports(), root.tree(), root.statuses(), root.id());
        cli.action("ls", &Console::CLI::showList).global();
        cli.action("cd", &Console::CLI::changeDirectory, {"path"}).global();
        cli->setStayOpen(true);
        cli->setTerminals({t1.get(), t2.get()});
        cli.onMaintain(&Console::CLI::processCommands);

        RunningCLI worker{*cli};
        waitFor([&] { return t1->attached() && t2->attached(); }, "attached terminals did not attach");

        CHECK(t1->current() == folder.id());
        CHECK(t2->current() == rootId);

        const auto sendLine = [](Console::Platform::AttachConnection& conn, std::string_view text) {
            REQUIRE(conn.writeAll(Console::Attach::encodeFrame(Console::Attach::FrameType::Data, text)));
            conn.flush();
        };
        const auto drainData = [](Console::Platform::AttachConnection& conn, std::string& rx, std::string& out,
                                  bool& closed) {
            char buf[4096];
            while (true) {
                const int n = conn.read(buf, sizeof(buf));
                if (n > 0) {
                    rx.append(buf, static_cast<size_t>(n));
                    continue;
                }
                if (n < 0) closed = true;
                break;
            }
            Console::Attach::FrameType type{};
            std::string payload;
            while (Console::Attach::tryDecodeFrame(rx, type, payload) == Console::Attach::DecodeStatus::Ok) {
                if (type == Console::Attach::FrameType::Data)
                    out.append(payload);
                else if (type == Console::Attach::FrameType::Close)
                    closed = true;
            }
        };

        std::string rx1, out1, rx2, out2;
        bool closed1 = false, closed2 = false;

        Logger::info("Test", "log_marker_xyz");
        sendLine(*c2, "ls\r");
        waitFor(
            [&] {
                runtime.nodes.ops.maintain();
                drainData(*c1, rx1, out1, closed1);
                drainData(*c2, rx2, out2, closed2);
                return out1.find("log_marker_xyz") != std::string::npos && out2.find("folder") != std::string::npos;
            },
            "expected log delivery on client 1 and ls output on client 2");
        CHECK(out2.find("log_marker_xyz") == std::string::npos);

        // Exiting client 1 closes only client 1; client 2 stays active.
        sendLine(*c1, "exit\r");
        waitFor(
            [&] {
                runtime.nodes.ops.maintain();
                drainData(*c1, rx1, out1, closed1);
                return t1->done() && closed1;
            },
            "exit did not detach client 1");
        CHECK(!t2->done());

        cli->setTerminals({t2.get()});
        sendLine(*c2, "cd folder\r");
        waitFor(
            [&] {
                runtime.nodes.ops.maintain();
                return t2->current() == folder.id();
            },
            "client 2 could not continue after client 1 exited");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(CLI_VtTerminalEmitsOscTitleOnAttachAndPathChange, Lattice::Fixture) {
    struct FakeChannel final : Console::ByteChannel {
        std::string output;
        bool enter() override { return true; }
        void leave() override {}
        int readByte(int) override { return EndOfInput; }
        void write(std::string_view text) override { output.append(text); }
        void flush() override {}
    };

    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto keys = root.emplace<Console::KeyBindings, Lattice::Table>("keys");
        auto channel = std::make_unique<FakeChannel>();
        auto* raw = channel.get();
        auto terminal = root.emplace<Console::VtTerminal, Console::Terminal>("vt", keys, std::move(channel));
        terminal->attach();
        CHECK(raw->output.find("\033]0;CLI: Root\a") != std::string::npos);

        raw->output.clear();
        terminal->setCurrent(rootId, "/ClassicMD/Universe1");
        CHECK(raw->output.find("\033]0;CLI: /ClassicMD/Universe1\a") != std::string::npos);
        terminal->detach();
    }
    runtime.nodes.ops.destroyBranch(rootId);
}
