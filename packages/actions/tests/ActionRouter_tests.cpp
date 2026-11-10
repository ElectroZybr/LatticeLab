#include <lattice-test/Tests.hpp>
// Router over runtime exports; inputs are plain test objects.
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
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
