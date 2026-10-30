#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "KeyBindings.hpp"

namespace Console {

/// The input line as in a text field: cursor, selection, words and a clipboard. Positions
/// are byte offsets on UTF-8 character boundaries.
class LineEditor {
public:
    const std::string& text() const noexcept { return text_; }
    size_t cursor() const noexcept { return cursor_; }
    /// Selected bytes `[first, second)`; empty when nothing is selected.
    std::pair<size_t, size_t> selection() const noexcept;
    const std::string& clipboard() const noexcept { return clipboard_; }

    /// Types `text` in place of the selection.
    void insert(std::string_view text);
    /// Replaces the line, the cursor at its end.
    void set(std::string text);
    /// Edits of the line; false when the intent has nothing to do (no selection to copy).
    bool apply(Intent intent);

private:
    bool eraseSelection();
    void move(size_t position, bool select);

    std::string text_;
    size_t cursor_ = 0;
    std::optional<size_t> anchor_;
    std::string clipboard_;
};

}
