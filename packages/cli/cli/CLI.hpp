#pragma once

#include <optional>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/TextFormatter.hpp>

#include "Command.hpp"
#include "Terminal.hpp"

namespace Console {

/**
 @file CLI.hpp
 @brief Интерактивный интерфейс управления runtime Lattice

 обрабатывает подключенные терминалы, позволяет работать с экспортируемыми параметрами
 позволяет просматривать, вызывать, менять значения параметров и таблиц.
 предоставляет навигацию по дереву компонентов.

 Инфраструктурный объект: получает runtime views через конструктор, а текущий набор
 терминалов — от композиции (setTerminals в configure). Команды, параметры темы и
 запуск как сервиса объявляются в композиции.

 Терминалы обслуживает поток CLI. Строки и ответы передаются без ожидания;
 processCommands выполняется только на host, не обращаясь к физическим терминалам.
*/

class CLI final {
public:
    /// @param context node whose runtime root becomes the initial terminal path.
    CLI(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId context);

    /// Host: replace the terminal set. Removed sessions and their pending work are
    /// cancelled before returning; new terminals attach on the I/O thread.
    void setTerminals(std::vector<Terminal*> terminals);

    /// Serve terminals until stopped or all terminals close. `idle` is called each poll.
    void run(const std::function<void()>& idle);
    void requestStop() { stop_ = true; }
    /// Host checkpoint: execute queued lines, returning replies to the I/O thread.
    void processCommands();

    void showList(Lattice::ActionContext& context) const;
    void showHelp(Lattice::ActionContext& context) const;
    /// With a pattern: matching nodes (label, type, implementation) and the path to them.
    void showTree(Lattice::ActionContext& context, std::optional<std::string> pattern) const;
    /// Subtree of params and actions: only nodes that own exports or lead to them. With a
    /// pattern: exports whose name matches it, or all exports of a node whose label does.
    void showExports(Lattice::ActionContext& context, std::optional<std::string> pattern) const;
    void showLogo() const;
    /// Choices that pending branches wait for: `renderer ∈ {Software, Hardware} #12`.
    void changeDirectory(Lattice::ActionContext& context, std::string path) const;

    Lattice::TextTheme& theme() noexcept { return theme_; }

private:
    bool pollTerminals();

    std::atomic<bool> stop_{false};
    struct Reply {
        std::string text;
        Lattice::NodeId current = Lattice::InvalidNodeId;
        std::string path;
        std::optional<Terminal::Menu> menu;
        std::optional<std::string> status;
        std::optional<Terminal::Completion> completion;
    };

    /// Give a reply to its terminal: text, navigation, a menu (as text where it cannot be shown).
    void deliver(Terminal& terminal, Reply& reply);
    struct Session {
        uint64_t id;
        Terminal* terminal; // Borrowed only under mutex_; requests carry the id.
        Lattice::NodeId current;
        bool started = false;
        bool closed = false;
        size_t pending = 0;
        std::deque<Reply> replies;
        /// `--watch`: the `progress` of `node` polled into the status line until it is finished.
        struct Watch {
            Lattice::NodeId node;
            bool polling = false;
            std::chrono::steady_clock::time_point next, sampled;
            uint64_t done = 0;
            double rate = 0.0;
        };
        std::optional<Watch> watch;
    };

    struct Request {
        uint64_t session;
        std::string line;
        bool startup = false;
        bool progress = false; // a poll of the session's watch
        bool complete = false; // `line` is typed text to complete
        Lattice::NodeId node = Lattice::InvalidNodeId;
    };
    /// Node that owns an export: `--watch` polls its `progress`, whether named or `#id`.
    Lattice::NodeId owner(Lattice::ExportId id) const;
    /// Host: one poll of a session's watch.
    void pollProgress(const Request& request);

    std::mutex mutex_;
    std::vector<Session> sessions_;
    std::deque<Request> requests_;
    uint64_t nextSession_ = 1;
    bool processing_ = false; // host only: a command may enter maintain recursively.
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    std::string rootPath_;
    Console::CommandDispatcher commands_;
    ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    // The shared system theme: its exported styles recolor every output, not a copy.
    Lattice::TextTheme& theme_ = Lattice::TextTheme::system();
};

}
