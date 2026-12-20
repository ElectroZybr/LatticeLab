#include "KeyBindings.hpp"

#include <algorithm>
#include <format>

#include <lattice-tools/Exception.hpp>

#include "Keys.hpp"
#include "ValueParser.hpp"

namespace Console {
namespace {

std::array<KeyList, size_t(Intent::Count)> defaultKeys() {
    std::array<KeyList, size_t(Intent::Count)> keys;
    const auto bind = [&](Intent intent, std::vector<std::string> list) {
        keys[size_t(intent)] = KeyList(std::move(list));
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
    return keys;
}

}

KeyBindings::KeyBindings() : keys_(defaultKeys()) {}

std::optional<Intent> KeyBindings::findIntent(std::string_view name) noexcept {
    for (size_t i = 0; i < IntentNames.size(); ++i)
        if (IntentNames[i] == name) return Intent(i);
    return std::nullopt;
}

std::vector<Intent> KeyBindings::intents(std::string_view key) const {
    std::vector<Intent> result;
    for (size_t index = 0; index < keys_.size(); ++index)
        if (keys_[index].contains(key)) result.push_back(Intent(index));
    return result;
}

void KeyBindings::edit(std::string verb, std::string triggers) {
    const auto intent = findIntent(verb);
    if (!intent) throw Lattice::Exception<KeyBindings>("unknown CLI bind '{}'", verb);
    setTriggers(size_t(*intent), triggers);
}

Lattice::ParamResult KeyBindings::loadPreset(Lattice::DocumentIO& io, const std::filesystem::path& file) {
    try {
        const auto document = io.read(file);
        const auto* section = document.section("binds");
        if (!section || !section->is<Lattice::Object>())
            return Lattice::reject(Lattice::ParamError::Invalid, "document has no [binds] section");

        auto next = defaultKeys();
        for (const auto& [name, value] : section->require<Lattice::Object>()) {
            const auto intent = findIntent(name);
            if (!intent) throw Lattice::Exception<KeyBindings>("unknown CLI bind '{}'", name);
            next[size_t(*intent)] = KeyList::parse(value);
        }
        keys_ = std::move(next);
        ++stamp_;
        markClean();
        return {};
    } catch (const std::exception& error) {
        return Lattice::reject(Lattice::ParamError::Invalid,
                               std::format("{}: {}", file.filename().string(), error.what()));
    }
}

Lattice::Document KeyBindings::capture() const {
    Lattice::Object binds;
    for (size_t i = 0; i < IntentNames.size(); ++i)
        binds.emplace(std::string(IntentNames[i]), Lattice::Value{keys_[i].toString()});
    return Lattice::Document{Lattice::Object{{"binds", Lattice::Value{std::move(binds)}}}};
}

std::string_view KeyBindings::verb(size_t row) const {
    if (row >= size_t(Intent::Count))
        throw Lattice::Exception<KeyBindings>("Row {} is out of range [0, {})", row, IntentNames.size());
    return IntentNames[row];
}

std::string KeyBindings::triggers(size_t row) const {
    if (row >= size_t(Intent::Count))
        throw Lattice::Exception<KeyBindings>("Row {} is out of range [0, {})", row, IntentNames.size());
    return keys_[row].toString();
}

std::optional<size_t> KeyBindings::findRow(std::string_view verb) const noexcept {
    if (const auto intent = findIntent(verb)) return size_t(*intent);
    return std::nullopt;
}

void KeyBindings::setTriggers(size_t row, const std::string& expression) {
    if (row >= size_t(Intent::Count))
        throw Lattice::Exception<KeyBindings>("Row {} is out of range [0, {})", row, IntentNames.size());
    auto parsed = KeyList::parse(Lattice::Value{expression});
    keys_[row] = std::move(parsed);
    ++changes_;
    ++stamp_;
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
