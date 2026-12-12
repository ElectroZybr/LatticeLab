#include <lattice-test/Tests.hpp>
// Binds loaded through IO into the router; no window or GPU required.
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>

#include <actions/BindsLoader.hpp>
#include <shell/GlfwKeyboard.hpp>
#include <shell/GlfwMouse.hpp>

using namespace Lattice;

namespace {

class TestInput final : public InputAPI {
public:
    std::set<std::string> held;
    void registerTriggers(TriggerRegistry& triggers) override {
        for (const char* name : {"A", "B"}) ids_[name] = triggers.create({.name = name}, name);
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
}

TEST(Shell_contracts, Lattice::Fixture) {
    int fired = 0;
    double speed = 1.0;
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        ::NodeBuild root{rootId, runtime.nodes};
        root.globalAction("fire", [&] { ++fired; });
        root.globalParam("speed", speed);

        TestInput input;
        struct MemoryIO final : DocumentIO {
            Document doc{Object{{"binds", Object{{"fire", "A"}, {"speed", Object{{"add", Array{"B", 0.5, "hold"}}}}}}}};
            Document read(const std::filesystem::path&) const override { return doc; }
            void write(const std::filesystem::path&, const Document&) const override {}
            bool supports(const std::filesystem::path&) const override { return true; }
        } io;
        ActionRouter router{root.exports(), rootId, {&input}};
        BindsLoader binds{router, io};
        binds.loadFile("shell-binds.toml");

        input.held = {"A", "B"};
        router.tick();
        router.tick();
        REQUIRE((fired == 1), "press binding fires once");
        REQUIRE((speed == 2.0), "hold binding adds every frame");
        router.unregisterInput(input);

        GlfwKeyboard keyboard;
        GlfwMouse mouse;
        router.registerInput(keyboard);
        router.registerInput(mouse);
        glm::vec2 look{}, cursor{};
        double zoom = 0;
        int forward = 0;
        root.globalAction("forward", [&] { ++forward; });
        root.globalParam("look", look);
        root.globalParam("zoom", zoom);
        root.globalParam("cursor", cursor);
        int modQuit = 0;
        root.globalAction("modQuit", [&] { ++modQuit; });
        binds.load(Value{Object{{"forward", Array{"KeyW", "hold"}},
                                {"modQuit", "Mod+KeyQ"},
                                {"look", Array{"MouseDelta+MouseRight", "axis2"}},
                                {"zoom", Array{"MouseWheel", "axis"}},
                                {"cursor", Array{"MousePos", "axis2"}}}});
        keyboard.onKey(GLFW_KEY_W, GLFW_PRESS);
        keyboard.onKey(Shell::Platform::PrimaryModifierIsSuper ? GLFW_KEY_LEFT_SUPER : GLFW_KEY_LEFT_CONTROL,
                       GLFW_PRESS);
        keyboard.onKey(GLFW_KEY_Q, GLFW_PRESS);
        mouse.onMove(100, 100);
        mouse.onMove(104, 106);
        mouse.onButton(GLFW_MOUSE_BUTTON_RIGHT, GLFW_PRESS);
        mouse.onScroll(0, 2);
        router.tick();
        REQUIRE((forward == 1 && modQuit == 1 && look == glm::vec2(4, 6) && zoom == 2),
                "keyboard/mouse bindings reach runtime exports");
        mouse.beginFrame();
        mouse.onButton(GLFW_MOUSE_BUTTON_RIGHT, GLFW_RELEASE);
        router.tick();
        REQUIRE((forward == 2 && look == glm::vec2{} && zoom == 0), "hold repeats while mouse deltas clear");
        REQUIRE((cursor == glm::vec2(104, 106)), "absolute cursor survives an idle frame");
        CHECK(GlfwKeyboard::keyName(GLFW_KEY_A) == "KeyA");
        CHECK(GlfwKeyboard::keyName(GLFW_KEY_ENTER) == "Enter");
        router.unregisterInput(mouse);
        router.unregisterInput(keyboard);
    }
    runtime.nodes.ops.destroyBranch(rootId);
    std::cout << "Shell: binds load through IO and drive the router\n";
}
