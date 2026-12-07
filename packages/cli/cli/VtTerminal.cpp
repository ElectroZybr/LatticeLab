#include "VtTerminal.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <lattice-tools/TextFormatter.hpp>

#include "Keys.hpp"
#include "LineEditor.hpp"
#include "ValueParser.hpp"

namespace Console {
namespace {

std::string styled(std::string_view text, Lattice::TextStyle style) {
    Lattice::TextFormatter formatted;
    formatted.append(text, style);
    return formatted.render();
}

// Copy to the system clipboard through the terminal (OSC 52); terminals without it ignore it.
std::string clipboardSequence(std::string_view text) {
    constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    for (size_t index = 0; index < text.size(); index += 3) {
        uint32_t chunk = uint32_t(static_cast<unsigned char>(text[index])) << 16;
        if (index + 1 < text.size()) chunk |= uint32_t(static_cast<unsigned char>(text[index + 1])) << 8;
        if (index + 2 < text.size()) chunk |= static_cast<unsigned char>(text[index + 2]);
        for (size_t digit = 0; digit < 4; ++digit)
            encoded += index + digit <= text.size() ? Alphabet[(chunk >> (18 - 6 * digit)) & 63] : '=';
    }
    return "\033]52;c;" + encoded + "\a";
}

size_t characterCount(std::string_view text) {
    size_t count = 0;
    for (const unsigned char byte : text)
        if ((byte & 0xc0) != 0x80) ++count;
    return count;
}

}

struct VtTerminal::Impl {
    VtTerminal& owner;
    std::unique_ptr<ByteChannel> channel;

    Impl(VtTerminal& owner, std::unique_ptr<ByteChannel> byteChannel) : owner(owner), channel(std::move(byteChannel)) {}

    void start() {
        std::lock_guard lock(mutex);
        if (started) return;

        interactive = channel && channel->enter();

        started = true;
        if (interactive) {
            writeTitleUnlocked();
            redrawUnlocked();
        }
    }

    void finish() {
        std::lock_guard lock(mutex);
        if (!started) return;

        if (interactive && channel) {
            clearPromptUnlocked();
            if (transientVisible) channel->write("\n");
            transientVisible = false;
            menu.reset();
            channel->write("\033[0 q\033[?25h");
            channel->flush();
        }

        if (channel) channel->leave();

        interactive = false;
        started = false;
    }

    void write(std::string_view text) {
        std::lock_guard lock(mutex);
        if (!channel) return;

        const bool transient = !text.empty() && text.front() == '\r';
        if (started && interactive && transient) {
            clearPromptUnlocked();
            channel->write(text);
            channel->flush();
            transientVisible = text.back() != '\n';
            if (!transientVisible) redrawUnlocked();
            return;
        }

        if (started && interactive) {
            clearPromptUnlocked();
            if (transientVisible) {
                channel->write("\n");
                transientVisible = false;
            }
        }
        channel->write(text);
        if (started && interactive)
            redrawUnlocked();
        else
            channel->flush();
    }

    /// Everything already typed or pasted up to the end of a line, drawn once.
    Terminal::Input pollInput() {
        bool edited = false;
        while (true) {
            int byte = readByte(0);
            if (byte < 0) {
                std::lock_guard lock(mutex);
                if (edited) redrawUnlocked();
                return {.closed = byte == ByteChannel::EndOfInput, .complete = completionRequestUnlocked()};
            }

            std::lock_guard lock(mutex);
            if (menu) return menuKeyUnlocked(byte);
            const auto key = decodeKey(byte, [this](int timeout) { return readByte(timeout); });
            if (!key.text.empty()) {
                editor.insert(key.text);
                edited = true;
                continue;
            }
            for (const Intent intent : owner.keys_.intents(key.name)) {
                if (intent == Intent::Submit) {
                    std::string line = editor.text();
                    editor.set({});
                    submitUnlocked(line);
                    return {.line = std::move(line)};
                }
                if (intent == Intent::Close && editor.text().empty()) return {.closed = true};
                if (applyUnlocked(intent)) {
                    edited = true;
                    break;
                }
            }
        }
    }

    /// An intent beyond the line itself (hint, history, clipboard) or an edit of it.
    bool applyUnlocked(Intent intent) {
        const bool atEnd = editor.cursor() == editor.text().size();
        switch (intent) {
        case Intent::Complete: return acceptHintUnlocked();
        case Intent::Right:
            if (atEnd && acceptHintUnlocked()) return true;
            break;
        case Intent::HistoryPrev:
            if (history.empty() || historyIndex == 0) return false;
            editor.set(history[--historyIndex]);
            return true;
        case Intent::HistoryNext:
            if (historyIndex >= history.size()) return false;
            ++historyIndex;
            editor.set(historyIndex == history.size() ? std::string{} : history[historyIndex]);
            return true;
        default: break;
        }
        if (!editor.apply(intent)) return false;
        if ((intent == Intent::Copy || intent == Intent::Cut) && channel)
            channel->write(clipboardSequence(editor.clipboard()));
        return true;
    }

    /// The rest of the first completion, kept while typing along it in any case; only with the cursor at the end.
    std::string_view hintUnlocked() const {
        const auto& input = editor.text();
        const auto [first, last] = editor.selection();
        if (first != last || editor.cursor() != input.size() || input.empty() || !input.starts_with(hint.text) ||
            hint.lines.empty() || !startsWithText(hint.lines.front(), input))
            return {};
        return std::string_view(hint.lines.front()).substr(input.size());
    }

    bool acceptHintUnlocked() {
        if (hintUnlocked().empty()) return false;
        editor.set(hint.lines.front());
        return true;
    }

    /// Asks for completions once per new input, only at the end of the line.
    std::optional<std::string> completionRequestUnlocked() {
        const auto& input = editor.text();
        if (!interactive || editor.cursor() != input.size() || input.empty() || input == requested) return std::nullopt;
        requested = input;
        return input;
    }

    void setCompletion(Terminal::Completion value) {
        std::lock_guard lock(mutex);
        hint = std::move(value);
        redrawUnlocked();
    }

    int readByte(int timeoutMs) { return channel ? channel->readByte(timeoutMs) : ByteChannel::EndOfInput; }

    /// Echo a submitted line in place of the prompt and keep it in the history.
    void submitUnlocked(const std::string& line) {
        hint = {};
        requested.clear();
        if (interactive && channel) {
            const auto& style = owner.style();
            clearPromptUnlocked();
            channel->write(styled(path, style.pathColor));
            channel->write("\n");
            channel->write(styled(style.prompt, style.promptColor));
            channel->write(" ");
            channel->write(line);
            channel->write("\n");
            channel->flush();
            if (!line.empty()) {
                if (history.empty() || history.back() != line) history.push_back(line);
                historyIndex = history.size();
            }
        }
        redrawUnlocked();
    }

    bool openMenu(const Terminal::Menu& value) {
        std::lock_guard lock(mutex);
        if (!started || !interactive || value.options.empty()) return false;
        menu = value;
        if (menu->selected >= menu->options.size()) menu->selected = 0;
        redrawUnlocked();
        return true;
    }

    void closeMenuUnlocked() {
        clearPromptUnlocked();
        menu.reset();
        if (channel) channel->write("\033[?25h");
    }

    Terminal::Input menuKeyUnlocked(int byte) {
        auto& current = *menu;
        const auto move = [&](int step) {
            const auto count = current.options.size();
            current.selected = (current.selected + (step < 0 ? count - 1 : 1)) % count;
        };
        const auto key = decodeKey(byte, [this](int timeout) { return readByte(timeout); });
        const std::string_view name = key.name.empty() ? std::string_view(key.text) : std::string_view(key.name);
        if (name == "Enter") {
            std::string line = current.command + ' ' + current.options[current.selected];
            closeMenuUnlocked();
            submitUnlocked(line);
            return {.line = std::move(line)};
        }
        if (name == "Up" || name == "k" || name == "Shift+Tab")
            move(-1);
        else if (name == "Down" || name == "j" || name == "Tab")
            move(1);
        else if (name == "Esc" || name == "q" || name == "Ctrl+C")
            closeMenuUnlocked();
        redrawUnlocked();
        return {};
    }

    void drawMenuUnlocked() {
        if (!channel) return;
        const auto& style = owner.style();
        const auto& current = *menu;
        channel->write("\033[?25l\r\033[2K");
        channel->write(styled(path, style.pathColor));
        channel->write("\n");
        channel->write(styled(style.prompt, style.promptColor));
        channel->write(" ");
        channel->write(current.name.empty() ? current.command : current.name);
        channel->write("  ");
        channel->write(styled("↑↓ choose · Enter accept · Esc cancel", Lattice::TextStyle::Dim));
        for (size_t i = 0; i < current.options.size(); ++i) {
            const auto& option = current.options[i];
            channel->write("\n  ");
            channel->write(i == current.selected ? styled("› " + option, style.promptColor | Lattice::TextStyle::Bold)
                                                 : "  " + option);
            if (option == current.current) channel->write(styled("  •", Lattice::TextStyle::Dim));
        }
        channel->flush();
        shownLines = 2 + current.options.size();
        promptVisible = true;
    }

    void redrawUnlocked() {
        if (!started || !interactive || !channel) return;

        clearPromptUnlocked();

        if (menu) {
            drawMenuUnlocked();
            return;
        }

        const auto& style = owner.style();

        channel->write("\033[");
        channel->write(std::to_string(static_cast<int>(style.cursor)));
        channel->write(" q\r\033[2K");
        if (!status.empty()) {
            channel->write(status);
            channel->write("\n\r\033[2K");
        }
        // The selection in reverse video, then the hint.
        const std::string_view input = editor.text();
        const auto [first, last] = editor.selection();
        channel->write(styled(path, style.pathColor));
        channel->write("\n");
        channel->write(styled(style.prompt, style.promptColor));
        channel->write(" ");
        channel->write(input.substr(0, first));
        channel->write("\033[7m");
        channel->write(input.substr(first, last - first));
        channel->write("\033[27m");
        channel->write(input.substr(last));
        const auto ghost = hintUnlocked();
        if (!ghost.empty()) channel->write(styled(ghost, Lattice::TextStyle::Dim));

        const size_t tail = characterCount(input.substr(editor.cursor())) + characterCount(ghost);
        if (tail != 0) {
            channel->write("\033[");
            channel->write(std::to_string(tail));
            channel->write("D");
        }

        channel->flush();
        shownLines = status.empty() ? 2 : 3;
        promptVisible = true;
    }

    void clearPromptUnlocked() {
        if (!promptVisible || !channel) return;

        channel->write("\r\033[2K");
        for (size_t line = 1; line < shownLines; ++line) channel->write("\033[1A\r\033[2K");
        promptVisible = false;
    }

    void writeTitleUnlocked() {
        if (interactive && channel) channel->write("\033]0;CLI: " + path + "\a");
    }

    void setPath(std::string value) {
        std::lock_guard lock(mutex);
        path = std::move(value);
        if (started) writeTitleUnlocked();
        redrawUnlocked();
    }

    void setStatus(std::string value) {
        std::lock_guard lock(mutex);
        if (status == value) return;
        status = std::move(value);
        redrawUnlocked();
    }

    std::mutex mutex;
    LineEditor editor;
    std::vector<std::string> history;
    size_t historyIndex = 0;
    std::string path = "Root";
    std::string status;
    Terminal::Completion hint;
    std::string requested;
    bool interactive = false;
    bool started = false;
    bool promptVisible = false;
    bool transientVisible = false;
    std::optional<Terminal::Menu> menu;
    size_t shownLines = 2;
};

VtTerminal::VtTerminal(const KeyBindings& keys, std::unique_ptr<ByteChannel> channel)
    : keys_(keys), impl_(std::make_unique<Impl>(*this, std::move(channel))) {}

VtTerminal::~VtTerminal() { detach(); }

void VtTerminal::onAttach() { impl_->start(); }
void VtTerminal::onDetach() { impl_->finish(); }
Terminal::Input VtTerminal::onPoll() { return impl_->pollInput(); }
void VtTerminal::onWrite(std::string_view text) { impl_->write(text); }
void VtTerminal::onPathChanged(std::string path) { impl_->setPath(std::move(path)); }
bool VtTerminal::onMenu(const Menu& menu) { return impl_->openMenu(menu); }
void VtTerminal::onStatus(std::string status) { impl_->setStatus(std::move(status)); }
void VtTerminal::onCompletion(Completion completion) { impl_->setCompletion(std::move(completion)); }

}
