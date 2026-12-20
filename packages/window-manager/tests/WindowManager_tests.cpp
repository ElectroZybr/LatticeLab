#include <cstdlib>
#include <lattice-test/Tests.hpp>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <actions/ActionRouter.hpp>
#include <window-manager/GlfwWindow.hpp>
#include <window-manager/Sdl3Window.hpp>
#include <window-manager/Window.hpp>
#include <window-manager/platform/ModKey.hpp>

using namespace Lattice;

namespace {

class StubWindow final : public WindowAPI {
public:
    bool open = true;
    bool isFocused = true;
    std::vector<WindowEvent> queued;

    bool shouldClose() const override { return !open; }
    void requestClose() override { open = false; }
    void pollEvents() override {}
    std::vector<WindowEvent> takeEvents() override { return std::exchange(queued, {}); }
    bool focused() const override { return isFocused; }
    glm::vec2 windowSize() const override { return {800.f, 600.f}; }
    glm::vec2 framebufferSize() const override { return {800.f, 600.f}; }
    float contentScale() const override { return 1.f; }
    bool fullscreen() const override { return false; }
    void setFullscreen(bool) override {}
    NativeWindow native() const override { return {}; }
    void show() override {}
    void setTitle(std::string_view) override {}
};

class StubFrame final : public FrameAPI {
public:
    InputCapture capture{};
    int frames = 0;

    InputCapture processEvents(std::span<const WindowEvent>) override { return capture; }
    void frame(float) override { ++frames; }
};

} // namespace

TEST(WindowManager_contracts, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        int fired = 0;
        root.action("fire", [&] { ++fired; }).global();

        ActionRouter router{root.exports(), rootId};
        router.bind("fire", "KeyA");

        StubWindow win;
        StubFrame frame;
        ManagedWindow managed{.native = &win, .frame = &frame};
        WindowSystem sys{router};
        sys.setWindows({&managed});

        // Absorbed keyboard event does not fire ActionRouter.
        frame.capture = {.keyboard = true, .pointer = false};
        win.queued.push_back(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyA"});
        int ticks = 0;
        sys.run([&] {
            if (++ticks > 1) sys.requestStop();
        });
        CHECK(frame.frames == 1);
        CHECK(fired == 0);

        CHECK(GlfwWindow::keyName(GLFW_KEY_A) == "KeyA");
        CHECK(GlfwWindow::keyName(GLFW_KEY_ENTER) == "Enter");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(WindowManager_windowInputTranslatesEvents, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        int quitFired = 0;
        int forwardCount = 0;
        glm::vec2 look{};
        glm::vec2 cursor{};
        double zoom = 0.0;
        root.action("quit", [&] { ++quitFired; }).global();
        root.action("forward", [&] { ++forwardCount; }).global();
        root.param("look", look).global();
        root.param("cursor", cursor).global();
        root.param("zoom", zoom).global();

        WindowInput input;
        ActionRouter router{root.exports(), rootId, {&input}};
        router.bind("quit", "Mod+KeyQ");
        router.bind("forward", "KeyW", ActionMode::OnHold);
        router.bindAxis2("look", "MouseDelta+MouseLeft");
        router.bindAxis("zoom", "MouseWheel");
        router.bindAxis2("cursor", "MousePos");

        const uint8_t modFlag =
#if defined(__APPLE__)
            WindowMod::Super;
#else
            WindowMod::Ctrl;
#endif
        input.push(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyW"});
        input.push(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyQ", .mods = modFlag});
        input.push(WindowEvent{.kind = WindowEvent::Kind::MouseMove, .x = 100.f, .y = 100.f});
        input.push(WindowEvent{.kind = WindowEvent::Kind::MouseMove, .x = 104.f, .y = 106.f});
        input.push(WindowEvent{.kind = WindowEvent::Kind::MouseButton, .button = 0, .pressed = true});
        input.push(WindowEvent{.kind = WindowEvent::Kind::MouseWheel, .y = 2.f});
        router.tick();
        REQUIRE((quitFired == 1 && forwardCount == 1 && look == glm::vec2(4, 6) && zoom == 2.0),
                "WindowInput drives action, hold, axis2 and axis bindings");

        input.beginFrame();
        input.push(WindowEvent{.kind = WindowEvent::Kind::MouseButton, .button = 0, .pressed = false});
        router.tick();
        REQUIRE((forwardCount == 2 && look == glm::vec2{} && zoom == 0.0 && cursor == glm::vec2(104, 106)),
                "deltas clear while absolute cursor and held keys persist");

        input.beginFrame();
        input.push(WindowEvent{.kind = WindowEvent::Kind::Focus, .pressed = false});
        router.tick();
        REQUIRE((forwardCount == 2), "focus loss releases held keys");
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(WindowManager_multiWindowFocusReentrancyAndTarget, Lattice::Fixture) {
    Context runtime;
    const NodeId rootId = runtime.nodes.factory.folder(InvalidNodeId, "root");
    const NodeId childId = runtime.nodes.factory.folder(rootId, "scene");
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        Lattice::NodeBuild child{childId, runtime.nodes};
        int rootHits = 0;
        int childHits = 0;
        StubWindow winA, winB;
        StubFrame frameA, frameB;
        winA.isFocused = false;
        winB.isFocused = true;
        ManagedWindow mA{.name = "main", .native = &winA, .frame = &frameA};
        ManagedWindow mB{.name = "popout-1", .native = &winB, .frame = &frameB};

        ActionRouter router{root.exports(), rootId};
        WindowSystem sys{router};
        root.action("ping", [&] { ++rootHits; });
        child.action("ping", [&] { ++childHits; });
        root.action("reconfigure", [&] { sys.setWindows({&mB}); });
        router.bind("ping", "KeyP");
        router.bind("reconfigure", "KeyR");

        sys.setWindows({&mA, &mB});
        sys.setTarget(childId);
        CHECK(sys.findWindow("main") == &mA);
        CHECK(sys.findWindow("") == &mB);
        CHECK(sys.findWindow("missing") == nullptr);

        // Unfocused winA event is absorbed from ActionRouter while focused winB routes to child target + triggers
        // setWindows() reentrantly inside router_.tick().
        winA.queued.push_back(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyP"});
        winB.queued.push_back(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyP"});
        winB.queued.push_back(WindowEvent{.kind = WindowEvent::Kind::Key, .pressed = true, .keyCode = "KeyR"});

        int ticks = 0;
        sys.run([&] {
            if (++ticks > 1) sys.requestStop();
        });
        CHECK(frameA.frames == 0); // removed during router_.tick() before frame() loop
        CHECK(frameB.frames == 1);
        CHECK(childHits == 1);
        CHECK(rootHits == 0);
        CHECK(sys.windows().size() == 1);
    }
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(WindowManager_platformModKeyAndOptionalLiveGlfw, Lattice::Fixture) {
#if defined(__APPLE__)
    CHECK(WindowManager::Platform::PrimaryModifierIsSuper);
#else
    CHECK(!WindowManager::Platform::PrimaryModifierIsSuper);
#endif
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* x11 = std::getenv("DISPLAY");
    if ((!wayland || !*wayland) && (!x11 || !*x11)) return;

    GlfwWindow win;
    CHECK(!win.focused());
    CHECK(!win.shouldClose());
    win.setDecorated(false); // early-out when already false
    win.setWindowSize({640.f, 480.f});
    win.setWindowPosition({80.f, 60.f});
    win.setPointerLock(true);
    for (const auto& ev : win.takeEvents()) CHECK(ev.kind != WindowEvent::Kind::MouseLeave);
    win.setPointerLock(false);
    win.startSystemMove();
    win.startSystemResize(WindowEdge::BottomRight);
    win.minimize();
    win.requestClose();
    CHECK(win.shouldClose());
}

TEST(WindowManager_sdl3BackendAndHitTest, Lattice::Fixture) {
    CHECK(Sdl3Window::keyName(SDL_SCANCODE_A) == "KeyA");
    CHECK(Sdl3Window::keyName(SDL_SCANCODE_RETURN) == "Enter");
    CHECK(Sdl3Window::keyName(SDL_SCANCODE_LGUI) == "MetaLeft");

    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* x11 = std::getenv("DISPLAY");
    if ((!wayland || !*wayland) && (!x11 || !*x11)) return;

    Sdl3Window win;
    CHECK(win.supportsHitTest());
    CHECK(!win.decorated());
    CHECK(win.native().kind != NativeWindow::Kind::None);
    win.setHitTest([](glm::vec2 p) { return p.y < 30.f ? WindowHit::Draggable : WindowHit::Normal; });
    win.setWindowSize({640.f, 480.f});
    win.setPointerLock(true);
    win.setPointerLock(false);
    win.setHitTest({});
    win.requestClose();
    CHECK(win.shouldClose());
}
