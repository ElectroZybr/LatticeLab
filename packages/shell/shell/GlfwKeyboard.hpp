#pragma once

#include <actions/InputState.hpp>
#include <array>
#include <GLFW/glfw3.h>
#include "platform/ModKey.hpp"

class GlfwKeyboard final : public InputAPI {
public:
    GlfwKeyboard() { keys_.fill(InvalidTriggerId); }

    void registerTriggers(TriggerRegistry& triggers) override {
        keys_.fill(InvalidTriggerId);

        for (const auto& desc : kGlfwKeys) {
            TriggerId id = triggers.find(desc.name);

            if (!TriggerRegistry::valid(id))
                id = triggers.create({.name = std::string(desc.name), .kind = InputKind::Button});

            keys_[desc.glfw] = id;
            state_.ensure(id);
        }

        for (size_t i = 0; i < std::size(kVirtualKeys); ++i) {
            const auto& desc = kVirtualKeys[i];

            TriggerId id = triggers.find(desc.name);
            if (!TriggerRegistry::valid(id))
                id = triggers.create({.name = std::string(desc.name), .kind = InputKind::Button});

            virtualKeys_[i] = {.id = id, .left = desc.left, .right = desc.right};

            state_.ensure(id);
        }
    }

    bool down(TriggerId id) const override { return state_.down(id); }
    bool pressed(TriggerId id) const override { return state_.pressed(id); }
    bool released(TriggerId id) const override { return state_.released(id); }

    double axis(TriggerId id) const override { return state_.axis(id); }
    glm::vec2 axis2(TriggerId id) const override { return state_.axis2(id); }

    void beginFrame() { state_.beginFrame(); }

    static std::string_view keyName(int glfwKey) noexcept {
        for (const auto& desc : kGlfwKeys)
            if (desc.glfw == glfwKey) return desc.name;
        return {};
    }

    void onKey(int key, int action) {
        if (key < 0 || key >= int(keys_.size())) return;

        const TriggerId id = keys_[key];
        if (id == InvalidTriggerId) return;

        if (action == GLFW_PRESS)
            state_.button(id, true);
        else if (action == GLFW_RELEASE)
            state_.button(id, false);
        else
            return;

        for (const auto& virtualKey : virtualKeys_) {
            if (key != virtualKey.left && key != virtualKey.right) continue;

            state_.button(virtualKey.id, state_.down(keys_[virtualKey.left]) || state_.down(keys_[virtualKey.right]));
        }
    }

private:
    InputState state_;

    struct VirtualKey {
        TriggerId id;
        int left;
        int right;
    };

    struct VirtualKeyDesc {
        std::string_view name;
        int left;
        int right;
    };

    // Either side of a modifier, named as the `key` values of W3C UI Events.
    static constexpr VirtualKeyDesc kVirtualKeys[] = {
        {"Control", GLFW_KEY_LEFT_CONTROL, GLFW_KEY_RIGHT_CONTROL},
        {"Shift", GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT},
        {"Alt", GLFW_KEY_LEFT_ALT, GLFW_KEY_RIGHT_ALT},
        {"Meta", GLFW_KEY_LEFT_SUPER, GLFW_KEY_RIGHT_SUPER},
        {"Mod", Shell::Platform::PrimaryModifierIsSuper ? GLFW_KEY_LEFT_SUPER : GLFW_KEY_LEFT_CONTROL,
         Shell::Platform::PrimaryModifierIsSuper ? GLFW_KEY_RIGHT_SUPER : GLFW_KEY_RIGHT_CONTROL}};

    std::array<VirtualKey, std::size(kVirtualKeys)> virtualKeys_{};

    struct KeyDesc {
        int glfw;
        std::string_view name;
    };

    std::array<TriggerId, GLFW_KEY_LAST + 1> keys_;

    // Names are the `code` values of W3C UI Events, so binds read the same as for the keys of a web page.
    static constexpr KeyDesc kGlfwKeys[] = {
        {GLFW_KEY_A, "KeyA"},
        {GLFW_KEY_B, "KeyB"},
        {GLFW_KEY_C, "KeyC"},
        {GLFW_KEY_D, "KeyD"},
        {GLFW_KEY_E, "KeyE"},
        {GLFW_KEY_F, "KeyF"},
        {GLFW_KEY_G, "KeyG"},
        {GLFW_KEY_H, "KeyH"},
        {GLFW_KEY_I, "KeyI"},
        {GLFW_KEY_J, "KeyJ"},
        {GLFW_KEY_K, "KeyK"},
        {GLFW_KEY_L, "KeyL"},
        {GLFW_KEY_M, "KeyM"},
        {GLFW_KEY_N, "KeyN"},
        {GLFW_KEY_O, "KeyO"},
        {GLFW_KEY_P, "KeyP"},
        {GLFW_KEY_Q, "KeyQ"},
        {GLFW_KEY_R, "KeyR"},
        {GLFW_KEY_S, "KeyS"},
        {GLFW_KEY_T, "KeyT"},
        {GLFW_KEY_U, "KeyU"},
        {GLFW_KEY_V, "KeyV"},
        {GLFW_KEY_W, "KeyW"},
        {GLFW_KEY_X, "KeyX"},
        {GLFW_KEY_Y, "KeyY"},
        {GLFW_KEY_Z, "KeyZ"},
        {GLFW_KEY_0, "Digit0"},
        {GLFW_KEY_1, "Digit1"},
        {GLFW_KEY_2, "Digit2"},
        {GLFW_KEY_3, "Digit3"},
        {GLFW_KEY_4, "Digit4"},
        {GLFW_KEY_5, "Digit5"},
        {GLFW_KEY_6, "Digit6"},
        {GLFW_KEY_7, "Digit7"},
        {GLFW_KEY_8, "Digit8"},
        {GLFW_KEY_9, "Digit9"},
        {GLFW_KEY_SPACE, "Space"},
        {GLFW_KEY_APOSTROPHE, "Quote"},
        {GLFW_KEY_COMMA, "Comma"},
        {GLFW_KEY_MINUS, "Minus"},
        {GLFW_KEY_PERIOD, "Period"},
        {GLFW_KEY_SLASH, "Slash"},
        {GLFW_KEY_SEMICOLON, "Semicolon"},
        {GLFW_KEY_EQUAL, "Equal"},
        {GLFW_KEY_LEFT_BRACKET, "BracketLeft"},
        {GLFW_KEY_BACKSLASH, "Backslash"},
        {GLFW_KEY_RIGHT_BRACKET, "BracketRight"},
        {GLFW_KEY_GRAVE_ACCENT, "Backquote"},
        {GLFW_KEY_WORLD_1, "IntlBackslash"},
        {GLFW_KEY_WORLD_2, "IntlRo"},
        {GLFW_KEY_ESCAPE, "Escape"},
        {GLFW_KEY_ENTER, "Enter"},
        {GLFW_KEY_TAB, "Tab"},
        {GLFW_KEY_BACKSPACE, "Backspace"},
        {GLFW_KEY_INSERT, "Insert"},
        {GLFW_KEY_DELETE, "Delete"},
        {GLFW_KEY_RIGHT, "ArrowRight"},
        {GLFW_KEY_LEFT, "ArrowLeft"},
        {GLFW_KEY_DOWN, "ArrowDown"},
        {GLFW_KEY_UP, "ArrowUp"},
        {GLFW_KEY_PAGE_UP, "PageUp"},
        {GLFW_KEY_PAGE_DOWN, "PageDown"},
        {GLFW_KEY_HOME, "Home"},
        {GLFW_KEY_END, "End"},
        {GLFW_KEY_CAPS_LOCK, "CapsLock"},
        {GLFW_KEY_SCROLL_LOCK, "ScrollLock"},
        {GLFW_KEY_NUM_LOCK, "NumLock"},
        {GLFW_KEY_PRINT_SCREEN, "PrintScreen"},
        {GLFW_KEY_PAUSE, "Pause"},
        {GLFW_KEY_F1, "F1"},
        {GLFW_KEY_F2, "F2"},
        {GLFW_KEY_F3, "F3"},
        {GLFW_KEY_F4, "F4"},
        {GLFW_KEY_F5, "F5"},
        {GLFW_KEY_F6, "F6"},
        {GLFW_KEY_F7, "F7"},
        {GLFW_KEY_F8, "F8"},
        {GLFW_KEY_F9, "F9"},
        {GLFW_KEY_F10, "F10"},
        {GLFW_KEY_F11, "F11"},
        {GLFW_KEY_F12, "F12"},
        {GLFW_KEY_F13, "F13"},
        {GLFW_KEY_F14, "F14"},
        {GLFW_KEY_F15, "F15"},
        {GLFW_KEY_F16, "F16"},
        {GLFW_KEY_F17, "F17"},
        {GLFW_KEY_F18, "F18"},
        {GLFW_KEY_F19, "F19"},
        {GLFW_KEY_F20, "F20"},
        {GLFW_KEY_F21, "F21"},
        {GLFW_KEY_F22, "F22"},
        {GLFW_KEY_F23, "F23"},
        {GLFW_KEY_F24, "F24"},
        {GLFW_KEY_F25, "F25"},
        {GLFW_KEY_KP_0, "Numpad0"},
        {GLFW_KEY_KP_1, "Numpad1"},
        {GLFW_KEY_KP_2, "Numpad2"},
        {GLFW_KEY_KP_3, "Numpad3"},
        {GLFW_KEY_KP_4, "Numpad4"},
        {GLFW_KEY_KP_5, "Numpad5"},
        {GLFW_KEY_KP_6, "Numpad6"},
        {GLFW_KEY_KP_7, "Numpad7"},
        {GLFW_KEY_KP_8, "Numpad8"},
        {GLFW_KEY_KP_9, "Numpad9"},
        {GLFW_KEY_KP_DECIMAL, "NumpadDecimal"},
        {GLFW_KEY_KP_DIVIDE, "NumpadDivide"},
        {GLFW_KEY_KP_MULTIPLY, "NumpadMultiply"},
        {GLFW_KEY_KP_SUBTRACT, "NumpadSubtract"},
        {GLFW_KEY_KP_ADD, "NumpadAdd"},
        {GLFW_KEY_KP_ENTER, "NumpadEnter"},
        {GLFW_KEY_KP_EQUAL, "NumpadEqual"},
        {GLFW_KEY_LEFT_SHIFT, "ShiftLeft"},
        {GLFW_KEY_LEFT_CONTROL, "ControlLeft"},
        {GLFW_KEY_LEFT_ALT, "AltLeft"},
        {GLFW_KEY_LEFT_SUPER, "MetaLeft"},
        {GLFW_KEY_RIGHT_SHIFT, "ShiftRight"},
        {GLFW_KEY_RIGHT_CONTROL, "ControlRight"},
        {GLFW_KEY_RIGHT_ALT, "AltRight"},
        {GLFW_KEY_RIGHT_SUPER, "MetaRight"},
        {GLFW_KEY_MENU, "ContextMenu"},
    };
};
