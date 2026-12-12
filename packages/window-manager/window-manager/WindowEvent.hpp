#pragma once

#include <cstdint>
#include <string_view>

/// Standard OS cursor shapes requested by UI toolkits.
enum class WindowCursor : uint8_t {
    Arrow = 0,
    IBeam,
    Crosshair,
    Pointer,
    ResizeEW,
    ResizeNS,
    ResizeNWSE,
    ResizeNESW,
    Move,
    NotAllowed,
};

/// Window resize edge for frameless system resize requests.
enum class WindowEdge : uint8_t {
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
};

/// Window hit-test region classification for native frameless move/resize.
enum class WindowHit : uint8_t {
    Normal = 0,
    Draggable,
    ResizeTopLeft,
    ResizeTop,
    ResizeTopRight,
    ResizeRight,
    ResizeBottomRight,
    ResizeBottom,
    ResizeBottomLeft,
    ResizeLeft,
};

namespace WindowMod {
inline constexpr uint8_t Shift = 1u << 0;
inline constexpr uint8_t Ctrl = 1u << 1;
inline constexpr uint8_t Alt = 1u << 2;
inline constexpr uint8_t Super = 1u << 3;
inline constexpr uint8_t CapsLock = 1u << 4;
inline constexpr uint8_t NumLock = 1u << 5;
} // namespace WindowMod

/// Backend-agnostic window UI event (no GLFW/SDL/OS keycodes).
struct WindowEvent {
    enum class Kind : uint8_t { MouseMove, MouseLeave, MouseButton, MouseWheel, Key, Char, Focus };
    Kind kind = Kind::MouseMove;
    float x = 0.0f;
    float y = 0.0f;
    int button = 0;           // 0=left, 1=right, 2=middle, 3=x1, 4=x2
    bool pressed = false;     // button/key down, or window focused
    bool repeat = false;      // key auto-repeat
    std::string_view keyCode; // W3C UI Events `code` (e.g. "KeyA", "Enter", "Backspace")
    uint32_t codepoint = 0;   // UTF-32 for Kind::Char
    uint8_t mods = 0;         // WindowMod bitmask
};

/// Events absorbed by a UI layer that should not reach the shared ActionRouter.
struct InputCapture {
    bool keyboard = false;
    bool pointer = false;

    bool blocks(const WindowEvent& ev) const noexcept {
        switch (ev.kind) {
        case WindowEvent::Kind::Key:
        case WindowEvent::Kind::Char: return keyboard;
        case WindowEvent::Kind::MouseMove:
        case WindowEvent::Kind::MouseButton:
        case WindowEvent::Kind::MouseWheel: return pointer;
        case WindowEvent::Kind::MouseLeave:
        case WindowEvent::Kind::Focus: return false;
        }
        return false;
    }
};
