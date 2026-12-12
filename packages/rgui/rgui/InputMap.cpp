#include "InputMap.hpp"

#include <array>
#include <utility>

namespace Rgui {

Rml::Input::KeyIdentifier toRmlKey(std::string_view code) noexcept {
    using namespace Rml::Input;
    if (code.size() == 4 && code.starts_with("Key")) {
        const char c = code[3];
        if (c >= 'A' && c <= 'Z') return static_cast<KeyIdentifier>(KI_A + (c - 'A'));
    }
    if (code.size() == 6 && code.starts_with("Digit")) {
        const char c = code[5];
        if (c >= '0' && c <= '9') return static_cast<KeyIdentifier>(KI_0 + (c - '0'));
    }
    if (code.size() == 7 && code.starts_with("Numpad")) {
        const char c = code[6];
        if (c >= '0' && c <= '9') return static_cast<KeyIdentifier>(KI_NUMPAD0 + (c - '0'));
    }
    static constexpr std::array<std::pair<std::string_view, KeyIdentifier>, 50> table{{
        {"Space", KI_SPACE},
        {"Enter", KI_RETURN},
        {"NumpadEnter", KI_NUMPADENTER},
        {"Tab", KI_TAB},
        {"Backspace", KI_BACK},
        {"Escape", KI_ESCAPE},
        {"Delete", KI_DELETE},
        {"Insert", KI_INSERT},
        {"Home", KI_HOME},
        {"End", KI_END},
        {"PageUp", KI_PRIOR},
        {"PageDown", KI_NEXT},
        {"ArrowLeft", KI_LEFT},
        {"ArrowRight", KI_RIGHT},
        {"ArrowUp", KI_UP},
        {"ArrowDown", KI_DOWN},
        {"ShiftLeft", KI_LSHIFT},
        {"ShiftRight", KI_RSHIFT},
        {"ControlLeft", KI_LCONTROL},
        {"ControlRight", KI_RCONTROL},
        {"AltLeft", KI_LMENU},
        {"AltRight", KI_RMENU},
        {"MetaLeft", KI_LMETA},
        {"MetaRight", KI_RMETA},
        {"CapsLock", KI_CAPITAL},
        {"NumLock", KI_NUMLOCK},
        {"ScrollLock", KI_SCROLL},
        {"Semicolon", KI_OEM_1},
        {"Equal", KI_OEM_PLUS},
        {"Comma", KI_OEM_COMMA},
        {"Minus", KI_OEM_MINUS},
        {"Period", KI_OEM_PERIOD},
        {"Slash", KI_OEM_2},
        {"Backquote", KI_OEM_3},
        {"BracketLeft", KI_OEM_4},
        {"Backslash", KI_OEM_5},
        {"BracketRight", KI_OEM_6},
        {"Quote", KI_OEM_7},
        {"F1", KI_F1},
        {"F2", KI_F2},
        {"F3", KI_F3},
        {"F4", KI_F4},
        {"F5", KI_F5},
        {"F6", KI_F6},
        {"F7", KI_F7},
        {"F8", KI_F8},
        {"F9", KI_F9},
        {"F10", KI_F10},
        {"F11", KI_F11},
        {"F12", KI_F12},
    }};
    for (const auto& [name, key] : table)
        if (name == code) return key;
    return KI_UNKNOWN;
}

int toRmlMods(uint8_t windowMods) noexcept {
    using namespace Rml::Input;
    int out = 0;
    if (windowMods & WindowMod::Ctrl) out |= KM_CTRL;
    if (windowMods & WindowMod::Shift) out |= KM_SHIFT;
    if (windowMods & WindowMod::Alt) out |= KM_ALT;
    if (windowMods & WindowMod::Super) out |= KM_META;
    if (windowMods & WindowMod::CapsLock) out |= KM_CAPSLOCK;
    if (windowMods & WindowMod::NumLock) out |= KM_NUMLOCK;
    return out;
}

WindowCursor toWindowCursor(std::string_view cssCursor) noexcept {
    if (cssCursor == "pointer") return WindowCursor::Pointer;
    if (cssCursor == "text") return WindowCursor::IBeam;
    if (cssCursor == "crosshair") return WindowCursor::Crosshair;
    if (cssCursor == "ew-resize" || cssCursor == "col-resize") return WindowCursor::ResizeEW;
    if (cssCursor == "ns-resize" || cssCursor == "row-resize") return WindowCursor::ResizeNS;
    if (cssCursor == "nwse-resize") return WindowCursor::ResizeNWSE;
    if (cssCursor == "nesw-resize") return WindowCursor::ResizeNESW;
    if (cssCursor == "move" || cssCursor == "grab" || cssCursor == "grabbing") return WindowCursor::Move;
    if (cssCursor == "not-allowed") return WindowCursor::NotAllowed;
    return WindowCursor::Arrow;
}

} // namespace Rgui
