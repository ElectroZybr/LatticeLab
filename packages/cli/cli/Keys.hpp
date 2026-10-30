#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace Console {

/// A key read from a raw terminal: a canonical name (`Ctrl+Shift+Left`) or typed text.
struct KeyPress {
    std::string name;
    std::string text;
};

/// `first` is the byte already read; `next(timeoutMs)` reads one more, negative when none.
KeyPress decodeKey(int first, const std::function<int(int)>& next);

/// `ctrl+shift+left` → `Ctrl+Shift+Left`: modifiers Ctrl, Alt, Shift in this order, then a
/// letter, a digit, a sign or a named key; nullopt when it is not a key.
std::optional<std::string> canonicalKey(std::string_view name);

}
