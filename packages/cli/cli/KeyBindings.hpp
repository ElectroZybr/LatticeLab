#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <lattice-tools/Document.hpp>
#include <lattice-tools/Param.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <lattice-tools/Value.hpp>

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

/// Keys of one intent: `"Ctrl+C"` or `"Ctrl+W, Alt+Backspace"`; empty unbinds.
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

/// Keys of the intents of the input line: a Lattice::Table node (`CLI/keys`) and `[binds]` presets.
class KeyBindings final : public Lattice::Table {
public:
    KeyBindings();

    static std::optional<Intent> findIntent(std::string_view name) noexcept;

    KeyList& keys(Intent intent) noexcept { return keys_[size_t(intent)]; }
    const KeyList& keys(Intent intent) const noexcept { return keys_[size_t(intent)]; }
    /// Intents bound to a canonical key name, in the order they are tried.
    std::vector<Intent> intents(std::string_view key) const;

    void edit(std::string verb, std::string triggers);
    int64_t changes() const noexcept { return changes_; }
    void markClean() noexcept { changes_ = 0; }

    Lattice::ParamResult loadPreset(Lattice::DocumentIO& io, const std::filesystem::path& file);
    Lattice::Document capture() const;

    // Lattice::Table contract
    using Lattice::Table::column;
    size_t rows() const noexcept override { return size_t(Intent::Count); }
    size_t columns() const noexcept override { return 2; }
    bool columnEditable(size_t index) const override { return index == 1; }
    Lattice::ColumnView column(size_t index) const override;
    void resize(size_t rows) override;

protected:
    void writeElement(size_t column, size_t row, const void* value) override;
    void written(size_t column, size_t row) override;

private:
    std::array<KeyList, size_t(Intent::Count)> keys_;
    std::array<std::string, size_t(Intent::Count)> colVerb_;
    std::array<std::string, size_t(Intent::Count)> colTriggers_;
    int64_t changes_ = 0;

    void syncColumns();
};

}
