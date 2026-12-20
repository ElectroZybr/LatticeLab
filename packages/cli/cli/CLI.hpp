#pragma once

#include <optional>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <Lattice/kernel/ExportsView.hpp>
#include <async/Job.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/TextFormatter.hpp>

#include "Command.hpp"
#include "Remote.hpp"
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
    CLI(Lattice::ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId context);

    /// Host: replace the terminal set. Removed sessions and their pending work are
    /// cancelled before returning; new terminals attach on the I/O thread.
    void setTerminals(std::vector<Terminal*> terminals);
    /// Host: `remotes` goes away; its sessions end, their terminals come back here.
    void forget(Remotes& remotes);

    /// Serve terminals until stopped or all terminals close (unless stayOpen is enabled). `idle` is called each poll.
    void run(const std::function<void()>& idle);
    void requestStop() { stop_ = true; }
    void setStayOpen(bool stay) noexcept { stayOpen_ = stay; }
    /// Host checkpoint: execute queued lines, returning replies to the I/O thread.
    void processCommands();

    void showList(Lattice::ActionContext& context) const;
    void showHelp(Lattice::ActionContext& context) const;
    /// With a pattern: matching nodes (label, type, implementation) and the path to them.
    void showTree(Lattice::ActionContext& context, std::optional<std::string> pattern) const;
    /// Subtree of params and actions: only nodes that own exports or lead to them. With a
    /// pattern: exports whose name matches it, or all exports of a node whose label does.
    void showExports(Lattice::ActionContext& context, std::optional<std::string> pattern) const;
    void showLogo(Lattice::ActionContext& context) const;
    /// The summary of the machine, as at startup: collected anew.
    void showSystemInfo(Lattice::ActionContext& context) const;
    /// Choices that pending branches wait for: `renderer ∈ {Software, Hardware} #12`.
    void changeDirectory(Lattice::ActionContext& context, std::string path) const;
    /// Host, from a command of the terminal: it goes to the CLI of `node` among `remotes` until `exit`.
    /// The owner of `remotes` calls forget before it goes.
    void openSession(Lattice::ActionContext& context, Remotes& remotes, std::string node);

    Lattice::TextTheme& theme() noexcept { return theme_; }

private:
    bool pollTerminals();

    std::atomic<bool> stop_{false};
    std::atomic<bool> stayOpen_{false};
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
        bool greeted = true;
        bool closed = false;
        size_t pending = 0;
        std::deque<Reply> replies;
        /// `--watch`: the progress of the job a command started, in the status line until it ends.
        struct Watch {
            Async::Job job;
            bool polling = false;
            std::chrono::steady_clock::time_point next, sampled;
            uint64_t done = 0;
            double rate = 0.0;
        };
        std::optional<Watch> watch;
        /// `session`: lines go to the CLI of another node until `exit`.
        struct Forward {
            Remotes* remotes;
            uint64_t id;
            std::string name;
            bool polling = false;
            std::chrono::steady_clock::time_point next;
        };
        std::optional<Forward> forward;
    };

    /// What a request does with a forwarded session.
    enum class Remote : uint8_t { None, Line, Complete, Poll, Close };
    struct Request {
        uint64_t session;
        std::string line;
        bool startup = false;
        bool progress = false; // a poll of the session's watch
        bool complete = false; // `line` is typed text to complete
        Lattice::NodeId node = Lattice::InvalidNodeId;
        Remote remote = Remote::None;
    };
    /// Host: one poll of a session's watch.
    void pollProgress(const Request& request);
    /// Host: a line, completion, poll or close of a forwarded session.
    void serveForward(const Request& request);
    /// Host: ends the session `session` opened that no terminal took.
    void closeOpened();

    std::mutex mutex_;
    std::vector<Session> sessions_;
    std::deque<Request> requests_;
    uint64_t nextSession_ = 1;
    bool processing_ = false; // host only: a command may enter maintain recursively.
    // Host only: the session `session` opened in the running command line.
    std::optional<Session::Forward> opened_;
    bool running_ = false; // a command line of a terminal runs: `session` has where to go
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    std::string rootPath_;
    Console::CommandDispatcher commands_;
    Lattice::ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::StatusView statuses_;
    // The shared system theme: its exported styles recolor every output, not a copy.
    Lattice::TextTheme& theme_ = Lattice::TextTheme::system();
};

}
