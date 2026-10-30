#include "LineEditor.hpp"

#include <algorithm>
#include <cctype>

namespace Console {
namespace {

size_t previousCharacter(std::string_view text, size_t position) {
    if (position == 0) return 0;
    --position;
    while (position != 0 && (static_cast<unsigned char>(text[position]) & 0xc0) == 0x80) --position;
    return position;
}

size_t nextCharacter(std::string_view text, size_t position) {
    if (position >= text.size()) return text.size();
    ++position;
    while (position < text.size() && (static_cast<unsigned char>(text[position]) & 0xc0) == 0x80) ++position;
    return position;
}

bool wordByte(char value) {
    const auto byte = static_cast<unsigned char>(value);
    return byte >= 0x80 || std::isalnum(byte) || byte == '_';
}

// Over the separators, then over the word: to its start going left, past its end going right.
size_t wordLeft(std::string_view text, size_t position) {
    while (position != 0 && !wordByte(text[position - 1])) --position;
    while (position != 0 && wordByte(text[position - 1])) --position;
    return position;
}

size_t wordRight(std::string_view text, size_t position) {
    while (position < text.size() && !wordByte(text[position])) ++position;
    while (position < text.size() && wordByte(text[position])) ++position;
    return position;
}

}

std::pair<size_t, size_t> LineEditor::selection() const noexcept {
    if (!anchor_ || *anchor_ == cursor_) return {cursor_, cursor_};
    return std::minmax(*anchor_, cursor_);
}

void LineEditor::insert(std::string_view text) {
    eraseSelection();
    text_.insert(cursor_, text);
    cursor_ += text.size();
}

void LineEditor::set(std::string text) {
    text_ = std::move(text);
    cursor_ = text_.size();
    anchor_.reset();
}

bool LineEditor::eraseSelection() {
    const auto [first, last] = selection();
    anchor_.reset();
    if (first == last) return false;
    text_.erase(first, last - first);
    cursor_ = first;
    return true;
}

void LineEditor::move(size_t position, bool select) {
    if (select && !anchor_) anchor_ = cursor_;
    if (!select) anchor_.reset();
    cursor_ = position;
}

bool LineEditor::apply(Intent intent) {
    const auto [first, last] = selection();
    const bool selected = first != last;
    switch (intent) {
    case Intent::Copy:
    case Intent::Cut:
        if (!selected) return false;
        clipboard_ = text_.substr(first, last - first);
        if (intent == Intent::Cut) eraseSelection();
        return true;
    case Intent::Paste:
        if (clipboard_.empty()) return false;
        insert(clipboard_);
        return true;
    case Intent::SelectAll:
        anchor_ = 0;
        cursor_ = text_.size();
        return true;
    case Intent::Cancel: anchor_.reset(); return selected;
    case Intent::Clear:
        if (text_.empty()) return false;
        set({});
        return true;
    case Intent::DeleteWordBack:
    case Intent::DeleteBack:
        if (!eraseSelection() && cursor_ != 0) {
            const size_t from =
                intent == Intent::DeleteBack ? previousCharacter(text_, cursor_) : wordLeft(text_, cursor_);
            text_.erase(from, cursor_ - from);
            cursor_ = from;
        }
        return true;
    case Intent::DeleteWordForward:
    case Intent::DeleteForward:
        if (!eraseSelection() && cursor_ != text_.size()) {
            const size_t to =
                intent == Intent::DeleteForward ? nextCharacter(text_, cursor_) : wordRight(text_, cursor_);
            text_.erase(cursor_, to - cursor_);
        }
        return true;
    case Intent::SelectWordLeft: move(wordLeft(text_, cursor_), true); return true;
    case Intent::SelectWordRight: move(wordRight(text_, cursor_), true); return true;
    case Intent::SelectLeft: move(previousCharacter(text_, cursor_), true); return true;
    case Intent::SelectRight: move(nextCharacter(text_, cursor_), true); return true;
    case Intent::SelectHome: move(0, true); return true;
    case Intent::SelectEnd: move(text_.size(), true); return true;
    case Intent::WordLeft: move(wordLeft(text_, cursor_), false); return true;
    case Intent::WordRight: move(wordRight(text_, cursor_), false); return true;
    // Arrows leave a selection at its side, as in text fields.
    case Intent::Left: move(selected ? first : previousCharacter(text_, cursor_), false); return true;
    case Intent::Right: move(selected ? last : nextCharacter(text_, cursor_), false); return true;
    case Intent::Home: move(0, false); return true;
    case Intent::End: move(text_.size(), false); return true;
    default: return false;
    }
}

}
