#include "Keys.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <vector>

namespace Console {
namespace {

enum Modifier : int { Shift = 1, Alt = 2, Ctrl = 4 };

constexpr std::array<std::string_view, 27> NamedKeys = {
    "Backspace", "Delete", "Enter", "Tab",    "Esc",      "Space",  "Left", "Right", "Up",
    "Down",      "Home",   "End",   "PageUp", "PageDown", "Insert", "F1",   "F2",    "F3",
    "F4",        "F5",     "F6",    "F7",     "F8",       "F9",     "F10",  "F11",   "F12"};

std::string withModifiers(int modifiers, std::string_view key) {
    return std::format("{}{}{}{}", modifiers & Ctrl ? "Ctrl+" : "", modifiers & Alt ? "Alt+" : "",
                       modifiers & Shift ? "Shift+" : "", key);
}

// A plain byte as a key name: control codes, Backspace, a letter as its capital.
std::string byteKey(int byte, int modifiers) {
    if (byte == 127) return withModifiers(modifiers, "Backspace");
    if (byte == 8) return withModifiers(modifiers | Ctrl, "Backspace");
    if (byte == '\t') return withModifiers(modifiers, "Tab");
    if (byte == '\r' || byte == '\n') return withModifiers(modifiers, "Enter");
    if (byte == 0) return withModifiers(modifiers | Ctrl, "Space");
    if (byte == ' ') return withModifiers(modifiers, "Space");
    if (byte >= 1 && byte <= 26) return withModifiers(modifiers | Ctrl, std::string(1, char('A' + byte - 1)));
    if (std::isupper(byte)) return withModifiers(modifiers | Shift, std::string(1, char(byte)));
    if (std::islower(byte)) return withModifiers(modifiers, std::string(1, char(std::toupper(byte))));
    if (byte > ' ' && byte < 127) return withModifiers(modifiers, std::string(1, char(byte)));
    return {};
}

// The final byte of `ESC [ … X` or `ESC O X` for cursor keys.
std::string_view cursorKey(int final) {
    switch (final) {
    case 'A': return "Up";
    case 'B': return "Down";
    case 'C': return "Right";
    case 'D': return "Left";
    case 'H': return "Home";
    case 'F': return "End";
    default: return {};
    }
}

// `ESC [ params final`: arrows, Home/End, `n~` keys; the second param carries modifiers + 1.
KeyPress decodeCsi(const std::function<int(int)>& next) {
    std::vector<int> params{0};
    int final = next(10);
    for (; final >= '0' && final <= ';'; final = next(10)) {
        if (final == ';')
            params.push_back(0);
        else if (final <= '9')
            params.back() = params.back() * 10 + (final - '0');
    }
    const int modifiers = params.size() > 1 && params[1] > 0 ? params[1] - 1 : 0;
    const auto key = [&](std::string_view name) { return KeyPress{.name = withModifiers(modifiers, name)}; };
    if (const auto name = cursorKey(final); !name.empty()) return key(name);
    if (final == 'Z') return KeyPress{.name = withModifiers(modifiers | Shift, "Tab")};
    if (final != '~') return {};
    switch (params[0]) {
    case 1:
    case 7: return key("Home");
    case 2: return key("Insert");
    case 3: return key("Delete");
    case 4:
    case 8: return key("End");
    case 5: return key("PageUp");
    case 6: return key("PageDown");
    case 15: return key("F5");
    case 17:
    case 18:
    case 19:
    case 20:
    case 21: return key(std::format("F{}", params[0] - 11));
    case 23:
    case 24: return key(std::format("F{}", params[0] - 12));
    default: return {};
    }
}

}

KeyPress decodeKey(int first, const std::function<int(int)>& next) {
    if (first == 27) {
        const int second = next(10);
        if (second < 0) return {.name = "Esc"};
        if (second == '[') return decodeCsi(next);
        if (second == 'O') {
            const int third = next(10);
            if (third >= 'P' && third <= 'S') return {.name = std::format("F{}", third - 'P' + 1)};
            return {.name = std::string(cursorKey(third))};
        }
        if (second == 27) return {.name = "Esc"};
        return {.name = byteKey(second, Alt)};
    }
    if (first >= 0x80) {
        // A UTF-8 character arrives whole: its continuation bytes are already there.
        std::string text(1, char(first));
        const size_t length = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : first >= 0xc0 ? 2 : 1;
        while (text.size() < length) {
            const int byte = next(10);
            if (byte < 0) break;
            text += char(byte);
        }
        return {.text = std::move(text)};
    }
    if (first >= ' ' && first < 127) return {.text = std::string(1, char(first))};
    return {.name = byteKey(first, 0)};
}

std::optional<std::string> canonicalKey(std::string_view name) {
    const auto equal = [](std::string_view a, std::string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
                                                  [](char x, char y) { return std::tolower(x) == std::tolower(y); });
    };
    int modifiers = 0;
    while (true) {
        const size_t plus = name.find('+');
        if (plus == std::string_view::npos || plus + 1 == name.size()) break;
        const std::string_view modifier = name.substr(0, plus);
        if (equal(modifier, "ctrl") || equal(modifier, "control"))
            modifiers |= Ctrl;
        else if (equal(modifier, "alt") || equal(modifier, "meta"))
            modifiers |= Alt;
        else if (equal(modifier, "shift"))
            modifiers |= Shift;
        else
            return std::nullopt;
        name.remove_prefix(plus + 1);
    }
    if (name.size() == 1 && name[0] > ' ' && name[0] < 127)
        return withModifiers(modifiers, std::string(1, char(std::toupper(name[0]))));
    for (const auto key : NamedKeys)
        if (equal(name, key)) return withModifiers(modifiers, key);
    if (equal(name, "Escape")) return withModifiers(modifiers, "Esc");
    if (equal(name, "Return")) return withModifiers(modifiers, "Enter");
    return std::nullopt;
}

}
