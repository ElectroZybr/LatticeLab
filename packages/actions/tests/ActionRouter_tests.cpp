#include <lattice-test/Tests.hpp>
// Router over runtime exports; inputs are plain test objects.
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <actions/ActionRouter.hpp>
#include <actions/BindsLoader.hpp>

using namespace Lattice;

namespace {

class TestInput final : public InputAPI {
public:
    std::set<std::string> held;
    void registerTriggers(TriggerRegistry& triggers) override {
        for (const char* name : {"A", "B", "Shift"}) ids_[name] = triggers.create({.name = name}, name);
    }
    bool down(TriggerId trigger) const override {
        for (const auto& name : held)
            if (ids_.at(name) == trigger) return true;
        return false;
    }
    bool pressed(TriggerId) const override { return false; }
    bool released(TriggerId) const override { return false; }

private:
    std::unordered_map<std::string, TriggerId> ids_;
};

// Reports triggers by name, like the keys of a web page: it registers none of its own.
class NamedInput final : public InputAPI {
public:
    std::set<std::string> held;
    void registerTriggers(TriggerRegistry& triggers) override { triggers_ = &triggers; }
    bool down(TriggerId trigger) const override {
        for (const auto& name : held)
            if (triggers_->find(name) == trigger) return true;
        return false;
    }
    bool pressed(TriggerId) const override { return false; }
    bool released(TriggerId) const override { return false; }

private:
    TriggerRegistry* triggers_ = nullptr;
};

struct Settings {
    bool enabled = false;
    double speed = 1.0;
    int fired = 0;
};
}

TEST(Actions_contracts, Lattice::Fixture) {
    Settings settings;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        root.globalParam("enabled", settings.enabled);
        root.globalParam("speed", settings.speed);
        root.globalAction("fire", [&] { ++settings.fired; });

        TestInput input;
        ActionRouter router{root.exports(), rootId, {&input}};
        router.bind("fire", "A");
        router.bindToggle("enabled", "A+Shift");
        router.bindAdd("speed", "B", 0.5);

        input.held = {"A"};
        router.tick();
        router.tick();
        REQUIRE((settings.fired == 1), "OnPress fires once while held");

        input.held = {};
        router.tick();
        input.held = {"A", "Shift"};
        router.tick();
        REQUIRE((settings.enabled && settings.fired == 1), "more specific chain wins");

        input.held = {"B"};
        router.tick();
        REQUIRE((settings.speed == 1.5), "add binding changes param");
        REQUIRE((router.down(runtime.nodes.context.role("speed"))), "binding state is queryable");

        router.unregisterInput(input);
        input.held = {"A"};
        router.tick();
        REQUIRE((settings.fired == 1), "unregistered input is ignored");
    }
    runtime.nodes.ops.destroyBranch(rootId);
    std::cout << "Actions: press, modifier chains and param bindings passed\n";
}

TEST(Actions_bindCreatesUnknownTrigger, Lattice::Fixture) {
    int fired = 0;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        root.globalAction("fire", [&] { ++fired; });
        ActionRouter router{root.exports(), rootId};
        router.bind("fire", "Control+KeyQ");
        NamedInput input;
        router.registerInput(input);
        input.held = {"KeyQ"};
        router.tick();
        REQUIRE((fired == 0), "the modifier is part of the chain");
        input.held = {"KeyQ", "Control"};
        router.tick();
        REQUIRE((fired == 1), "names no input registered become triggers");
        router.unregisterInput(input);
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Actions_setSpecificityAndLists, Lattice::Fixture) {
    int fired = 0;
    int suppressed = 0;
    int chord = 0;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        root.globalAction("fire", [&] { ++fired; });
        root.globalAction("plain", [&] { ++suppressed; });
        root.globalAction("chord", [&] { ++chord; });

        NamedInput input;
        ActionRouter router{root.exports(), rootId, {&input}};
        router.bind("fire", "Mod+KeyQ, KeyF");
        router.bind("plain", "KeyQ");
        router.bind("chord", "TriggerB+TriggerA");
        router.bind("plainA", "TriggerA");

        input.held = {"KeyQ", "Mod"};
        router.tick();
        REQUIRE((fired == 1 && suppressed == 0), "Mod+KeyQ fires and suppresses KeyQ");

        input.held = {"TriggerA", "TriggerB"};
        router.tick();
        REQUIRE((chord == 1), "set-inclusion suppression ignores token order");

        input.held = {};
        router.tick();
        input.held = {"KeyF"};
        router.tick();
        REQUIRE((fired == 2), "second comma-separated trigger fires");

        REQUIRE((!router.setTriggers("fire", "KeyA+")), "trailing + rejects");
        REQUIRE((!router.setTriggers("fire", "KeyA,,KeyB")), "empty list segment rejects");
        REQUIRE((router.setTriggers("fire", "")), "empty string unbinds");

        input.held = {"KeyF"};
        router.tick();
        REQUIRE((fired == 2), "unbound action does not fire");
        router.unregisterInput(input);
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Actions_tableContractAndExports, Lattice::Fixture) {
    int copied = 0;
    double speed = 1.0;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        root.globalAction("copy", [&] { ++copied; });
        root.globalParam("speed", speed);

        auto router = root.emplace<ActionRouter, Lattice::Table>("router", root.exports(), rootId);
        Lattice::exportTable(router);
        router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
        router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
        router.action("remove", &ActionRouter::remove, {"verb"});

        const ExportId viewId = runtime.nodes.exports.find(router.id(), "view");
        const ExportId addRowId = runtime.nodes.exports.find(router.id(), "addRow");
        const ExportId addId = runtime.nodes.exports.find(router.id(), "add");
        const ExportId editId = runtime.nodes.exports.find(router.id(), "edit");
        const ExportId removeId = runtime.nodes.exports.find(router.id(), "remove");
        REQUIRE((viewId != InvalidExportId && addRowId != InvalidExportId && addId != InvalidExportId &&
                 editId != InvalidExportId && removeId != InvalidExportId),
                "table and bind CRUD actions are exported on router node");

        ActionContext ctx{rootId};
        const Value addArgs[] = {Value{std::string("copy")}, Value{std::string("Mod+KeyC")}};
        runtime.nodes.exports.invoke(addId, ctx, addArgs);
        REQUIRE((router->rows() == 1 && router->columns() == 5), "table exposes 1 row and 5 columns");
        REQUIRE((router->column("verb").values<std::string>()[0] == "copy" &&
                 router->column("triggers").values<std::string>()[0] == "Mod+KeyC" &&
                 router->column("mode").values<std::string>()[0] == "press" &&
                 router->column("op").values<std::string>()[0] == "action"),
                "table column views reflect added bind");

        // Typed addRow and Table::write safely update std::string columns and re-parse chains.
        Table& table = *router.get();
        const size_t speedRow =
            table.addRow(std::string("speed"), std::string("KeyS"), std::string("press"), std::string("add"), 0.5);
        REQUIRE((speedRow == 1 && router->column("delta").values<double>()[1] == 0.5), "addRow appends typed row");

        const std::string newTrigger = "Alt+KeyC";
        table.write(1, 0, &newTrigger, tableType<std::string>());
        const std::string holdMode = "hold";
        table.write(2, 0, &holdMode, tableType<std::string>());
        REQUIRE(
            (router->findBind("copy")->triggers == "Alt+KeyC" && router->findBind("copy")->mode == ActionMode::OnHold),
            "Table::write updates triggers and mode");

        // Validation error rolls back std::string cell cleanly.
        bool rejectedBadTrigger = false;
        try {
            const std::string bad = "Alt+";
            table.write(1, 0, &bad, tableType<std::string>());
        } catch (const std::exception&) { rejectedBadTrigger = true; }
        REQUIRE((rejectedBadTrigger && router->column("triggers").values<std::string>()[0] == "Alt+KeyC"),
                "invalid Table::write rolls back cell value");

        NamedInput input;
        router->registerInput(input);
        input.held = {"Alt", "KeyC"};
        router->tick();
        router->tick();
        REQUIRE((copied == 2), "edited hold bind from Table::write fires each tick");
        router->unregisterInput(input);

        const Value editArgs[] = {Value{std::string("speed")}, Value{std::string("KeyF")},
                                  Value{std::string("release")}, Value{std::string("add")}, Value{1.25}};
        runtime.nodes.exports.invoke(editId, ctx, editArgs);
        REQUIRE((router->findBind("speed")->triggers == "KeyF" &&
                 router->findBind("speed")->mode == ActionMode::OnRelease && router->findBind("speed")->delta == 1.25),
                "edit action updates bind");

        const Value removeArgs[] = {Value{std::string("copy")}};
        runtime.nodes.exports.invoke(removeId, ctx, removeArgs);
        REQUIRE((router->rows() == 1 && !router->findBind("copy") && router->findBind("speed")),
                "remove action erases row and reindexes table");

        runtime.nodes.exports.invoke(viewId, ctx, {});
        REQUIRE((ctx.output().size() == 1 && std::get<ActionView>(ctx.output()[0]).type() == "Table"),
                "view action presents Table");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Actions_presetRoundTripAndChanges, Lattice::Fixture) {
    struct MemoryIO final : DocumentIO {
        mutable std::unordered_map<std::string, Document> files;
        Document read(const std::filesystem::path& p) const override { return files.at(p.string()); }
        void write(const std::filesystem::path& p, const Document& d) const override { files[p.string()] = d; }
        bool supports(const std::filesystem::path&) const override { return true; }
    } io;

    io.files["standard.toml"] = Document{Object{{"binds", Object{
                                                              {"copy", ""},
                                                              {"quit", Array{"Mod+KeyQ", "release"}},
                                                              {"flag", Array{"KeyT", "toggle"}},
                                                              {"boost", Object{{"add", Array{"KeyB", 0.5, "hold"}}}},
                                                              {"slow", Object{{"sub", Array{"KeyN", 0.25}}}},
                                                              {"look", Array{"MouseDelta+MouseLeft", "axis2"}},
                                                              {"zoom", Array{"MouseWheel", "axis"}},
                                                          }}}};
    io.files["broken.toml"] = Document{Object{{"binds", Object{{"quit", "Mod+"}}}}};

    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        ActionRouter router{root.exports(), rootId};
        BindsLoader binds{router, io};

        REQUIRE((binds.loadPreset("standard.toml")), "valid preset loads");
        REQUIRE((router.changes() == 0), "preset load resets change counter");
        REQUIRE((!binds.loadPreset("broken.toml")), "invalid preset fails cleanly");
        REQUIRE((router.findBind("quit") && router.findBind("quit")->triggers == "Mod+KeyQ"),
                "failed preset preserves existing binds");

        REQUIRE((router.setTriggers("copy", "Mod+KeyC") && router.changes() == 1), "editing increments changes");
        io.write("saved.toml", binds.capture());

        ActionRouter reloaded{root.exports(), rootId};
        BindsLoader reloadedLoader{reloaded, io};
        REQUIRE((reloadedLoader.loadPreset("saved.toml")), "captured document reloads cleanly");
        REQUIRE((reloaded.findBind("copy") && reloaded.findBind("copy")->triggers == "Mod+KeyC"),
                "edited trigger round-trips");
        REQUIRE((reloaded.findBind("quit") && reloaded.findBind("quit")->mode == ActionMode::OnRelease),
                "mode round-trips");
        REQUIRE((reloaded.findBind("flag") && reloaded.findBind("flag")->target == Target::Toggle),
                "toggle target round-trips");
        REQUIRE((reloaded.findBind("boost") && reloaded.findBind("boost")->target == Target::Add &&
                 reloaded.findBind("boost")->delta == 0.5 && reloaded.findBind("boost")->mode == ActionMode::OnHold),
                "add delta and hold mode round-trip");
        REQUIRE((reloaded.findBind("slow") && reloaded.findBind("slow")->target == Target::Add &&
                 reloaded.findBind("slow")->delta == -0.25),
                "sub delta round-trips");
        REQUIRE((reloaded.findBind("look") && reloaded.findBind("look")->target == Target::Axis2 &&
                 reloaded.findBind("zoom") && reloaded.findBind("zoom")->target == Target::Axis),
                "axis targets round-trip");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}
