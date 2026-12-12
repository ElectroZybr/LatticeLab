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

TEST(Actions_tableTsvRowOrder, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        int quitFired = 0;
        int forwardCount = 0;
        glm::vec2 look{};
        double zoom = 0.0;
        root.globalAction("quit", [&] { ++quitFired; });
        root.globalAction("forward", [&] { ++forwardCount; });
        root.globalParam("look", look);
        root.globalParam("zoom", zoom);

        struct AxisInput final : InputAPI {
            TriggerRegistry* triggers = nullptr;
            std::set<std::string> held;
            double wheelVal = 0.0;
            glm::vec2 deltaVal{};
            void registerTriggers(TriggerRegistry& t) override {
                triggers = &t;
                t.create({.name = "Axis1", .kind = InputKind::Axis}, "Axis1");
                t.create({.name = "Axis2", .kind = InputKind::Axis2}, "Axis2");
            }
            bool down(TriggerId id) const override {
                for (const auto& n : held)
                    if (triggers->find(n) == id) return true;
                return false;
            }
            bool pressed(TriggerId) const override { return false; }
            bool released(TriggerId) const override { return false; }
            double axis(TriggerId id) const override { return triggers->find("Axis1") == id ? wheelVal : 0.0; }
            glm::vec2 axis2(TriggerId id) const override {
                return triggers->find("Axis2") == id ? deltaVal : glm::vec2{};
            }
        } input;

        ActionRouter router{root.exports(), rootId, {&input}};

        // Simulate TSV table row writes left-to-right (verb -> triggers -> mode -> op -> delta).
        router.resize(4);
        auto writeRow = [&](size_t r, std::string verb, std::string trig, std::string mode, std::string op, double d) {
            router.set(0, r, Value{std::move(verb)});
            router.set(1, r, Value{std::move(trig)});
            router.set(2, r, Value{std::move(mode)});
            router.set(3, r, Value{std::move(op)});
            router.set(4, r, Value{d});
        };
        writeRow(0, "quit", "Mod+BtnQ", "press", "action", 0.0);
        writeRow(1, "forward", "BtnW", "hold", "action", 0.0);
        writeRow(2, "look", "Axis2+BtnL", "press", "axis2", 0.0);
        writeRow(3, "zoom", "Axis1", "press", "axis", 0.0);

        input.held = {"BtnW", "Mod", "BtnQ", "BtnL"};
        input.deltaVal = {4.f, 6.f};
        input.wheelVal = 2.0;
        router.tick();
        REQUIRE((quitFired == 1 && forwardCount == 1 && look == glm::vec2(4, 6) && zoom == 2.0),
                "TSV row order drives action, hold, axis2 and axis bindings");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}
