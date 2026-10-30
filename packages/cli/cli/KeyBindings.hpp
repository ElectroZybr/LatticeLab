#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Value.hpp>

namespace Console {

/// What a key does in the input line. Keys shared by several intents try them in this order:
/// the first one with something to do acts.
enum class Intent : uint8_t {
    Submit,
    Close,
    Complete,
    Copy,
    Cut,
    Paste,
    SelectAll,
    Cancel,
    Clear,
    DeleteWordBack,
    DeleteWordForward,
    DeleteBack,
    DeleteForward,
    SelectWordLeft,
    SelectWordRight,
    SelectLeft,
    SelectRight,
    SelectHome,
    SelectEnd,
    WordLeft,
    WordRight,
    Left,
    Right,
    Home,
    End,
    HistoryPrev,
    HistoryNext,
    Count
};

constexpr std::array<std::string_view, size_t(Intent::Count)> IntentNames = {
    "submit",
    "close",
    "complete",
    "copy",
    "cut",
    "paste",
    "select_all",
    "cancel",
    "clear",
    "delete_word_back",
    "delete_word_forward",
    "delete_back",
    "delete_forward",
    "select_word_left",
    "select_word_right",
    "select_left",
    "select_right",
    "select_home",
    "select_end",
    "word_left",
    "word_right",
    "left",
    "right",
    "home",
    "end",
    "history_prev",
    "history_next",
};

/// Keys of one intent, a param: `"Ctrl+C"` or `"Ctrl+W, Alt+Backspace"`; empty unbinds.
/// Written on the host while the terminal thread reads.
class KeyList {
public:
    KeyList() = default;
    KeyList(std::vector<std::string> keys) : keys_(std::move(keys)) {}
    KeyList(const KeyList& other);
    KeyList& operator=(const KeyList& other);

    bool contains(std::string_view key) const;
    std::string toString() const;
    /// Canonical keys from `"Key, Key"` (or a list of names); throws on what is not a key.
    static KeyList parse(const Lattice::Value& value);

private:
    mutable std::mutex mutex_;
    std::vector<std::string> keys_;
};

/// Keys of the intents of the input line: a node of the CLI branch, one param per intent
/// (`[CLI.keys]` in the config).
class KeyBindings {
public:
    KeyBindings();

    KeyList& keys(Intent intent) noexcept { return keys_[size_t(intent)]; }
    /// Intents bound to a canonical key name, in the order they are tried.
    std::vector<Intent> intents(std::string_view key) const;

private:
    std::array<KeyList, size_t(Intent::Count)> keys_;
};

}

template<>
struct Lattice::ParamAdapter<Console::KeyList> {
    static Value get(const Console::KeyList& keys) { return Value{keys.toString()}; }
    static void set(Console::KeyList& target, const Value& value) { target = Console::KeyList::parse(value); }
};
