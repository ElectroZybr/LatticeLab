#include "LocalTerminal.hpp"

#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#include <Lattice/tools/TextFormatter.hpp>

#include "Keys.hpp"
#include "LineEditor.hpp"
#include "ValueParser.hpp"

#if defined(_WIN32)
#include <conio.h>
#include <io.h>
#include <windows.h>
#else
#include <poll.h>
#include <termios.h>
#include <optional>
#include <unistd.h>
#endif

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

struct LocalTerminal::Impl {
    static constexpr int NoInput = -1;
    static constexpr int EndOfInput = -2;

    LocalTerminal& owner;

    explicit Impl(LocalTerminal& owner) : owner(owner) {}

    void start() {
        std::lock_guard lock(mutex);
        if (started) return;

#if defined(_WIN32)
        interactive = _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
        if (interactive) {
            inputHandle = GetStdHandle(STD_INPUT_HANDLE);
            outputHandle = GetStdHandle(STD_OUTPUT_HANDLE);
            inputConfigured = GetConsoleMode(inputHandle, &oldInputMode) != 0;
            outputConfigured = GetConsoleMode(outputHandle, &oldOutputMode) != 0;
            if (inputConfigured)
                SetConsoleMode(inputHandle,
                               oldInputMode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT));
            if (outputConfigured) SetConsoleMode(outputHandle, oldOutputMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
#else
        interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
        if (interactive && tcgetattr(STDIN_FILENO, &oldTermios) == 0) {
            termios raw = oldTermios;
            raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO | IEXTEN | ISIG));
            raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL));
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            terminalConfigured = tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == 0;
        }
#endif

        started = true;
        if (interactive) redrawUnlocked();
    }

    void finish() {
        std::lock_guard lock(mutex);
        if (!started) return;

        if (interactive) {
            clearPromptUnlocked();
            if (transientVisible) std::cout << '\n';
            transientVisible = false;
            menu.reset();
            std::cout << "\033[0 q\033[?25h" << std::flush;
        }

#if defined(_WIN32)
        if (inputConfigured) SetConsoleMode(inputHandle, oldInputMode);
        if (outputConfigured) SetConsoleMode(outputHandle, oldOutputMode);
        inputConfigured = false;
        outputConfigured = false;
#else
        if (terminalConfigured) tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldTermios);
        terminalConfigured = false;
#endif

        interactive = false;
        started = false;
    }

    void write(std::string_view text) {
        std::lock_guard lock(mutex);

        const bool transient = !text.empty() && text.front() == '\r';
        if (started && interactive && transient) {
            clearPromptUnlocked();
            std::cout << text << std::flush;
            transientVisible = text.back() != '\n';
            if (!transientVisible) redrawUnlocked();
            return;
        }

        if (started && interactive) {
            clearPromptUnlocked();
            if (transientVisible) {
                std::cout << '\n';
                transientVisible = false;
            }
        }
        std::cout << text;
        if (started && interactive)
            redrawUnlocked();
        else
            std::cout << std::flush;
    }

    /// Everything already typed or pasted up to the end of a line, drawn once.
    Terminal::Input pollInput() {
        bool edited = false;
        while (true) {
            int byte = readByte(0);
            if (byte < 0) {
                std::lock_guard lock(mutex);
                if (edited) redrawUnlocked();
                return {.closed = byte == EndOfInput, .complete = completionRequestUnlocked()};
            }

            std::lock_guard lock(mutex);
            if (menu) return menuKeyUnlocked(byte);
#if defined(_WIN32)
            // The Windows console gives Backspace as 8 and Ctrl+Backspace as 127.
            if (byte == 8 || byte == 127) byte = byte == 8 ? 127 : 8;
#endif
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
        if (intent == Intent::Copy || intent == Intent::Cut) std::cout << clipboardSequence(editor.clipboard());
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

    int readByte(int timeoutMs) {
#if defined(_WIN32)
        if (timeoutMs == 0 && !_kbhit()) return NoInput;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!_kbhit()) {
            if (std::chrono::steady_clock::now() >= deadline) return NoInput;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return _getch();
#else
        pollfd descriptor{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        const int result = ::poll(&descriptor, 1, timeoutMs);
        if (result == 0) return NoInput;
        if (result < 0 || (descriptor.revents & (POLLERR | POLLNVAL))) return NoInput;
        if (descriptor.revents & POLLIN) {
            unsigned char byte = 0;
            const ssize_t count = ::read(STDIN_FILENO, &byte, 1);
            return count == 1 ? byte : (count == 0 ? EndOfInput : NoInput);
        }
        return descriptor.revents & POLLHUP ? EndOfInput : NoInput;
#endif
    }

    /// Echo a submitted line in place of the prompt and keep it in the history.
    void submitUnlocked(const std::string& line) {
        hint = {};
        requested.clear();
        if (interactive) {
            const auto& style = owner.style();
            clearPromptUnlocked();
            std::cout << styled(path, style.pathColor) << '\n'
                      << styled(style.prompt, style.promptColor) << ' ' << line << '\n'
                      << std::flush;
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
        std::cout << "\033[?25h";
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
        const auto& style = owner.style();
        const auto& current = *menu;
        std::cout << "\033[?25l\r\033[2K" << styled(path, style.pathColor) << '\n'
                  << styled(style.prompt, style.promptColor) << ' '
                  << (current.name.empty() ? current.command : current.name) << "  "
                  << styled("↑↓ choose · Enter accept · Esc cancel", Lattice::TextStyle::Dim);
        for (size_t i = 0; i < current.options.size(); ++i) {
            const auto& option = current.options[i];
            std::cout << "\n  "
                      << (i == current.selected ? styled("› " + option, style.promptColor | Lattice::TextStyle::Bold)
                                                : "  " + option);
            if (option == current.current) std::cout << styled("  •", Lattice::TextStyle::Dim);
        }
        std::cout << std::flush;
        shownLines = 2 + current.options.size();
        promptVisible = true;
    }

    void redrawUnlocked() {
        if (!started || !interactive) return;

        clearPromptUnlocked();

        if (menu) {
            drawMenuUnlocked();
            return;
        }

        const auto& style = owner.style();

        std::cout << "\033[" << static_cast<int>(style.cursor) << " q\r\033[2K";
        if (!status.empty()) std::cout << status << "\n\r\033[2K";
        // The selection in reverse video, then the hint.
        const std::string_view input = editor.text();
        const auto [first, last] = editor.selection();
        std::cout << styled(path, style.pathColor) << '\n'
                  << styled(style.prompt, style.promptColor) << ' ' << input.substr(0, first) << "\033[7m"
                  << input.substr(first, last - first) << "\033[27m" << input.substr(last);
        const auto ghost = hintUnlocked();
        if (!ghost.empty()) std::cout << styled(ghost, Lattice::TextStyle::Dim);

        const size_t tail = characterCount(input.substr(editor.cursor())) + characterCount(ghost);
        if (tail != 0) std::cout << "\033[" << tail << 'D';

        std::cout << std::flush;
        shownLines = status.empty() ? 2 : 3;
        promptVisible = true;
    }

    void clearPromptUnlocked() {
        if (!promptVisible) return;

        std::cout << "\r\033[2K";
        for (size_t line = 1; line < shownLines; ++line) std::cout << "\033[1A\r\033[2K";
        promptVisible = false;
    }

    void setPath(std::string value) {
        std::lock_guard lock(mutex);
        path = std::move(value);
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

#if defined(_WIN32)
    HANDLE inputHandle = INVALID_HANDLE_VALUE;
    HANDLE outputHandle = INVALID_HANDLE_VALUE;
    DWORD oldInputMode = 0;
    DWORD oldOutputMode = 0;
    bool inputConfigured = false;
    bool outputConfigured = false;
#else
    termios oldTermios{};
    bool terminalConfigured = false;
#endif
};

LocalTerminal::LocalTerminal(const KeyBindings& keys) : keys_(keys), impl_(std::make_unique<Impl>(*this)) {}

LocalTerminal::~LocalTerminal() { detach(); }

void LocalTerminal::onAttach() { impl_->start(); }
void LocalTerminal::onDetach() { impl_->finish(); }
Terminal::Input LocalTerminal::onPoll() { return impl_->pollInput(); }
void LocalTerminal::onWrite(std::string_view text) { impl_->write(text); }
void LocalTerminal::onPathChanged(std::string path) { impl_->setPath(std::move(path)); }
bool LocalTerminal::onMenu(const Menu& menu) { return impl_->openMenu(menu); }
void LocalTerminal::onStatus(std::string status) { impl_->setStatus(std::move(status)); }
void LocalTerminal::onCompletion(Completion completion) { impl_->setCompletion(std::move(completion)); }

}
