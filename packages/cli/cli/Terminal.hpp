#pragma once

#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include "TerminalStyle.hpp"

namespace Console {

/**
 @file Terminal.hpp
 @brief Базовый интерфейс терминала.

 Terminal представляет подключаемую консоль. Хранит состояние подключения,
 текущую ноду и параметры отображения. Экспорт параметров — в композиции.
*/

class Terminal {
    std::atomic<bool> attached_{false};
    std::atomic<bool> logs_{true};
    Lattice::NodeId current_ = Lattice::InvalidNodeId;
    TerminalStyle style_;

public:
    Terminal() = default;

    const TerminalStyle& style() const noexcept { return style_; }
    TerminalStyle& style() noexcept { return style_; }
    bool receiveLogs() const noexcept { return logs_.load(); }
    void setReceiveLogs(bool enabled) noexcept { logs_.store(enabled); }
    virtual std::string initialPath() const { return {}; }
    virtual bool detachable() const { return false; }

    struct Input {
        std::optional<std::string> line;
        bool closed = false;
        /// Text typed up to the cursor that wants completions; answered by `complete`.
        std::optional<std::string> complete;
    };

    /// Whole lines that `text` may become, sorted; stale when the input has changed since.
    struct Completion {
        std::string text;
        std::vector<std::string> lines;
    };

    /// A choice offered as a list: the picked option comes back as the input line
    /// `command option`, as if typed.
    struct Menu {
        std::string command;
        std::string name; // what is chosen, for the heading
        std::string current;
        std::vector<std::string> options;
        size_t selected = 0;
    };

    virtual ~Terminal() = default;

    void attach() {
        if (!attached_.exchange(true)) onAttach();
    }

    void detach() {
        if (attached_.exchange(false)) onDetach();
    }

    bool attached() const noexcept { return attached_.load(); }

    /// Greeted at start (the logo); a session from another CLI already was there.
    virtual bool greeted() const { return true; }

    Lattice::NodeId current() const noexcept { return current_; }

    void setCurrent(Lattice::NodeId current, std::string path) {
        current_ = current;
        onPathChanged(std::move(path));
    }

    // poll() must be non-blocking so one CLI loop can serve many terminals.
    Input poll() { return attached() ? onPoll() : Input{}; }

    void write(std::string_view text) {
        if (attached()) onWrite(text);
    }

    /// Show `menu` to pick from; false when this terminal cannot (not interactive).
    bool openMenu(const Menu& menu) { return attached() && onMenu(menu); }

    /// A line kept above the prompt (a progress bar); empty removes it.
    void setStatus(std::string status) {
        if (attached()) onStatus(std::move(status));
    }

    void complete(Completion completion) {
        if (attached()) onCompletion(std::move(completion));
    }

protected:
    virtual void onAttach() = 0;
    virtual void onDetach() = 0;
    virtual Input onPoll() = 0;
    virtual void onWrite(std::string_view text) = 0;
    virtual void onPathChanged(std::string path) = 0;
    virtual bool onMenu(const Menu&) { return false; }
    virtual void onStatus(std::string) {}
    virtual void onCompletion(Completion) {}
};

}
