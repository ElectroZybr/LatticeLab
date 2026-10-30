#include "KeyBindings.hpp"

#include <algorithm>

#include <Lattice/tools/Exception.hpp>

#include "Keys.hpp"
#include "ValueParser.hpp"

namespace Console {

KeyBindings::KeyBindings() {
    const auto bind = [&](Intent intent, std::vector<std::string> keys) {
        keys_[size_t(intent)] = KeyList(std::move(keys));
    };
    bind(Intent::Submit, {"Enter"});
    bind(Intent::Close, {"Ctrl+D"});
    bind(Intent::Complete, {"Tab"});
    bind(Intent::Copy, {"Ctrl+C"});
    bind(Intent::Cut, {"Ctrl+X"});
    bind(Intent::Paste, {"Ctrl+V"});
    bind(Intent::SelectAll, {"Ctrl+A"});
    bind(Intent::Cancel, {"Esc"});
    bind(Intent::Clear, {"Ctrl+U"});
    bind(Intent::DeleteWordBack, {"Ctrl+Backspace", "Ctrl+W", "Alt+Backspace"});
    bind(Intent::DeleteWordForward, {"Ctrl+Delete", "Alt+D"});
    bind(Intent::DeleteBack, {"Backspace"});
    bind(Intent::DeleteForward, {"Delete"});
    bind(Intent::SelectWordLeft, {"Ctrl+Shift+Left"});
    bind(Intent::SelectWordRight, {"Ctrl+Shift+Right"});
    bind(Intent::SelectLeft, {"Shift+Left"});
    bind(Intent::SelectRight, {"Shift+Right"});
    bind(Intent::SelectHome, {"Shift+Home"});
    bind(Intent::SelectEnd, {"Shift+End"});
    bind(Intent::WordLeft, {"Ctrl+Left", "Alt+B"});
    bind(Intent::WordRight, {"Ctrl+Right", "Alt+F"});
    bind(Intent::Left, {"Left"});
    bind(Intent::Right, {"Right"});
    bind(Intent::Home, {"Home"});
    bind(Intent::End, {"End", "Ctrl+E"});
    bind(Intent::HistoryPrev, {"Up"});
    bind(Intent::HistoryNext, {"Down"});
}

std::vector<Intent> KeyBindings::intents(std::string_view key) const {
    std::vector<Intent> result;
    for (size_t index = 0; index < keys_.size(); ++index)
        if (keys_[index].contains(key)) result.push_back(Intent(index));
    return result;
}

KeyList::KeyList(const KeyList& other) {
    std::lock_guard lock(other.mutex_);
    keys_ = other.keys_;
}

KeyList& KeyList::operator=(const KeyList& other) {
    if (this == &other) return *this;
    std::scoped_lock lock(mutex_, other.mutex_);
    keys_ = other.keys_;
    return *this;
}

bool KeyList::contains(std::string_view key) const {
    std::lock_guard lock(mutex_);
    return std::ranges::contains(keys_, key);
}

std::string KeyList::toString() const {
    std::lock_guard lock(mutex_);
    std::string result;
    for (const auto& key : keys_) result += (result.empty() ? "" : ", ") + key;
    return result;
}

KeyList KeyList::parse(const Lattice::Value& value) {
    std::vector<std::string> names;
    if (value.is<Lattice::Array>()) {
        for (const auto& item : value.get<Lattice::Array>()) names.push_back(item.get<std::string>());
    } else {
        const auto source = value.get<std::string>();
        std::string_view text = source;
        while (!(text = trim(text)).empty()) {
            const size_t comma = text.find(',');
            names.emplace_back(trim(text.substr(0, comma)));
            text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
        }
    }
    std::vector<std::string> keys;
    for (const auto& name : names) {
        const auto key = canonicalKey(name);
        if (!key) throw Lattice::Exception<KeyList>("'{}' is not a key", name);
        keys.push_back(*key);
    }
    return KeyList(std::move(keys));
}

}
