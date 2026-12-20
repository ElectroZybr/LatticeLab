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
        Lattice::NodeBuild root{rootId, runtime.nodes};
        root.param("enabled", settings.enabled).global();
        root.param("speed", settings.speed).global();
        root.action("fire", [&] { ++settings.fired; }).global();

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
        Lattice::NodeBuild root{rootId, runtime.nodes};
        root.action("fire", [&] { ++fired; }).global();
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
        Lattice::NodeBuild root{rootId, runtime.nodes};
        root.action("fire", [&] { ++fired; }).global();
        root.action("plain", [&] { ++suppressed; }).global();
        root.action("chord", [&] { ++chord; }).global();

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

ExportId exportRouter(const ObjectBuild<ActionRouter>& router) {
    return router.table("binds", &ActionRouter::bindings)
        .stamp(&ActionRouter::revision)
        .resize(&ActionRouter::resize)
        .removeRow(&ActionRouter::removeRow)
        .findRow(&ActionRouter::findRow)
        .column("verb", &ActionRouter::BindEntry::verb)
        .write(&ActionRouter::setRowVerb)
        .column("triggers", &ActionRouter::BindEntry::triggers)
        .write(&ActionRouter::setRowTriggers)
        .column("mode", [](const ActionRouter::BindEntry& e) { return ActionRouter::modeName(e.mode); })
        .write(&ActionRouter::setRowMode)
        .column("op", [](const ActionRouter::BindEntry& e) { return ActionRouter::targetName(e.target); })
        .write(&ActionRouter::setRowOp)
        .column("delta", &ActionRouter::BindEntry::delta)
        .write(&ActionRouter::setRowDelta);
}

TEST(Actions_tableContractAndExports, Lattice::Fixture) {
    int copied = 0;
    double speed = 1.0;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        root.action("copy", [&] { ++copied; }).global();
        root.param("speed", speed).global();

        auto router = root.emplace<ActionRouter>("router", root.exports(), rootId);
        const ExportId bindsId = exportRouter(router);

        // Table is a first-class named export (`ExportKind::Table`), not fake CRUD exports.
        ExportsView view{runtime.nodes};
        REQUIRE(runtime.nodes.exports.owned(router.id()).size() == 1, "router node exposes only the binds table");
        REQUIRE((bindsId != InvalidExportId && view.kind(bindsId) == ExportKind::Table &&
                 view.find(router.id(), "binds") == bindsId),
                "router node exports named binds table");

        Table* table = view.table(bindsId);
        REQUIRE((table != nullptr && table->canAddRow() && table->canRemoveRow()), "table supports add and remove");
        REQUIRE(view.tableColumns(bindsId).size() == 5, "table exposes 5 columns");

        const Value copyRow[] = {Value{std::string("copy")}, Value{std::string("Mod+KeyC")}};
        REQUIRE(view.addTableRow(bindsId, copyRow) == 0, "prefix addTableRow appends row with defaults");
        REQUIRE((table->rows() == 1 && table->columns() == 5), "table exposes 1 row and 5 columns");
        REQUIRE((table->findRow("copy") == std::optional<size_t>{0}), "findRow resolves bind verb");
        const auto win = view.readTableRows(bindsId, TableWindow{0, 1});
        REQUIRE((win.totalRows == 1 && win.rows[0].get<Array>()[0].get<std::string>() == "copy" &&
                 win.rows[0].get<Array>()[1].get<std::string>() == "Mod+KeyC" &&
                 win.rows[0].get<Array>()[2].get<std::string>() == "press" &&
                 win.rows[0].get<Array>()[3].get<std::string>() == "action"),
                "table cells reflect added bind");

        // Full typed addTableRow and setTableCell safely update std::string columns and re-parse chains.
        const Value speedRowVals[] = {Value{std::string("speed")}, Value{std::string("KeyS")},
                                      Value{std::string("press")}, Value{std::string("add")}, Value{0.5}};
        const size_t speedRow = view.addTableRow(bindsId, speedRowVals);
        REQUIRE((speedRow == 1 && table->cell(4, 1).get<double>() == 0.5), "addTableRow appends typed row");

        view.setTableCell(bindsId, 0, "triggers", Value{std::string("Alt+KeyC")});
        view.setTableCell(bindsId, 0, "mode", Value{std::string("hold")});
        REQUIRE(
            (router->findBind("copy")->triggers == "Alt+KeyC" && router->findBind("copy")->mode == ActionMode::OnHold),
            "setTableCell updates triggers and mode");

        // Validation error leaves previous cell value intact.
        bool rejectedBadTrigger = false;
        try {
            view.setTableCell(bindsId, 0, "triggers", Value{std::string("Alt+")});
        } catch (const std::exception&) { rejectedBadTrigger = true; }
        REQUIRE((rejectedBadTrigger && table->cell(1, 0).get<std::string>() == "Alt+KeyC"),
                "invalid setTableCell preserves previous cell value");

        NamedInput input;
        router->registerInput(input);
        input.held = {"Alt", "KeyC"};
        router->tick();
        router->tick();
        REQUIRE((copied == 2), "edited hold bind from setTableCell fires each tick");
        router->unregisterInput(input);

        view.setTableCell(bindsId, 1, "triggers", Value{std::string("KeyF")});
        view.setTableCell(bindsId, 1, "mode", Value{std::string("release")});
        view.setTableCell(bindsId, 1, "delta", Value{1.25});
        REQUIRE((router->findBind("speed")->triggers == "KeyF" &&
                 router->findBind("speed")->mode == ActionMode::OnRelease && router->findBind("speed")->delta == 1.25),
                "cell writes update bind");

        view.removeTableRow(bindsId, 0);
        REQUIRE((table->rows() == 1 && !router->findBind("copy") && router->findBind("speed")),
                "removeTableRow erases row and reindexes table");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Actions_tableTsvRowOrder, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        int quitFired = 0;
        int forwardCount = 0;
        glm::vec2 look{};
        double zoom = 0.0;
        root.action("quit", [&] { ++quitFired; }).global();
        root.action("forward", [&] { ++forwardCount; }).global();
        root.param("look", look).global();
        root.param("zoom", zoom).global();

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

        auto router = root.emplace<ActionRouter>("router", root.exports(), rootId, std::vector<InputAPI*>{&input});
        const ExportId bindsId = exportRouter(router);

        Table& table = *ExportsView{runtime.nodes}.table(bindsId);

        // Simulate TSV table row writes left-to-right (verb -> triggers -> mode -> op -> delta).
        table.resize(4);
        auto writeRow = [&](size_t r, std::string verb, std::string trig, std::string mode, std::string op, double d) {
            table.set(0, r, Value{std::move(verb)});
            table.set(1, r, Value{std::move(trig)});
            table.set(2, r, Value{std::move(mode)});
            table.set(3, r, Value{std::move(op)});
            table.set(4, r, Value{d});
        };
        writeRow(0, "quit", "Mod+BtnQ", "press", "action", 0.0);
        writeRow(1, "forward", "BtnW", "hold", "action", 0.0);
        writeRow(2, "look", "Axis2+BtnL", "press", "axis2", 0.0);
        writeRow(3, "zoom", "Axis1", "press", "axis", 0.0);

        input.held = {"BtnW", "Mod", "BtnQ", "BtnL"};
        input.deltaVal = {4.f, 6.f};
        input.wheelVal = 2.0;
        router->tick();
        REQUIRE((quitFired == 1 && forwardCount == 1 && look == glm::vec2(4, 6) && zoom == 2.0),
                "TSV row order drives action, hold, axis2 and axis bindings");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}
