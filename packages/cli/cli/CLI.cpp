#include <algorithm>
#include "CLI.hpp"

#include <chrono>
#include <optional>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <lattice-tools/TreeFormatter.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-sysinfo/Output.hpp>

#include "Filter.hpp"
#include "Progress.hpp"
#include "ValueParser.hpp"

namespace Console {

namespace {

// Colors of the console's own marks, named for its markup (`<param>`): defined when the library loads; CLI exposes them
// as its params, not the palette's.
[[maybe_unused]] const auto ParamStyle = Lattice::TextTheme::system().define("param", TextStyle::rgb(0x28D08A));
[[maybe_unused]] const auto ActionStyle = Lattice::TextTheme::system().define("action", TextStyle::rgb(0xffff55));

std::string age(std::chrono::nanoseconds time) {
    using namespace std::chrono;
    if (time < 1s) return std::format("{} ms", duration_cast<milliseconds>(time).count());
    if (time < 120s) return std::format("{} s", duration_cast<seconds>(time).count());
    if (time < 120min) return std::format("{} min", duration_cast<minutes>(time).count());
    return std::format("{} h", duration_cast<hours>(time).count());
}

// Liveness as a dot in a theme color and a few words: `● up 16 ms`, `● stalled 3 s`, `● lost: silent`.
std::string statusMark(const Lattice::Status::Snapshot& status) {
    using State = Lattice::Status::State;
    // A sign of life older than this is shown: the work may have gone quiet.
    constexpr auto stale = std::chrono::seconds{3};
    const auto since = std::chrono::steady_clock::now() - status.updated;
    std::string_view color = "ok";
    switch (status.state) {
    case State::Ready: break;
    case State::Connecting:
    case State::Stalled: color = "a2"; break;
    case State::Lost:
    case State::Failed: color = "err"; break;
    case State::Left:
    case State::Offline: color = "mut"; break;
    }
    // Up with a detail is a role, not a state to watch (`host`): the word alone, without a dot.
    if (status.state == State::Ready && !status.detail.empty()) return std::format("<a2>{}</>", status.detail);
    auto mark = std::format("<{}>● {}</>", color, Lattice::Status::name(status.state));
    if (!status.detail.empty()) mark += std::format("<{}>: {}</>", color, status.detail);
    if (status.state != State::Ready || (status.beats && since >= stale))
        mark += std::format(" <mut>{}</>", age(since));
    else if (status.latency)
        mark += std::format(" <mut>{}</>", age(*status.latency));
    return mark;
}

std::string formatTreeNode(const Lattice::TreeNodeInfo& node, std::optional<Lattice::Status::Snapshot> status) {
    std::string line;

    switch (node.kind) {
    case Lattice::NodeKind::Folder: line = std::format("{} <a>F</>", node.name); break;

    case Lattice::NodeKind::Object:
        line = node.name.empty() ? std::format("{} <param>C</>", node.type)
                                 : std::format("{}<mut2>:{}</> <param>C</>", node.type, node.name);
        break;

    case Lattice::NodeKind::Slot:
        line = node.name.empty() ? node.type : std::format("{}<mut2>:{}</>", node.type, node.name);
        // Composition slots own their implementation in a child node: no object here.
        line += !node.implementation.empty() ? std::format("<mut2>::</><a2>{}</> <a2>S</>", node.implementation)
                                             : "<mut2>:</><a2>empty</> <a2>S</>";
        break;

    case Lattice::NodeKind::Binding: line = std::format("{} <action>λ</>", node.name); break;
    }

    line += std::format(" <mut2>#{}</>", node.id);
    // Services, devices, remote nodes: a dot of their liveness after the id.
    if (status) line += " " + statusMark(*status);
    return line;
}

// A dot in the color of a style param ("#28d08a bold"); a string that is no style (a column
// name such as "table.Color") gets none.
std::string withStylePreview(const Lattice::Value& value, std::string text) {
    Lattice::TextStyle style;
    try {
        style = Lattice::parseTextStyle(value.get<std::string>());
    } catch (const Lattice::ExceptionBase&) { return text; }
    TextFormatter preview;
    preview.append("●", style);
    return std::format("{} {}", preview.markup(), text);
}

std::string formatArguments(std::span<const std::string> names, size_t required) {
    const auto usage = argumentUsage(names, required);
    return usage.empty() ? usage : std::format(" <mut>{}</>", Lattice::TextMarkup::escape(usage));
}

// Params whose value is a text style: those of the palette (Theme) and `*color` ones get a preview dot.
// An ambiguous export has no owner.
bool styleParam(const Lattice::TreeView& tree, Lattice::NodeId owner, std::string_view name) {
    return (tree.contains(owner) && tree.label(owner) == "palette") || name.ends_with("color");
}

// Choice params of the roles ambiguous from `node`, among the exports visible there.
std::vector<Lattice::ExportId> unchosenChoices(const ExportsView& exports, Lattice::NodeId node) {
    const auto entries = exports.available(node);
    std::vector<Lattice::ExportId> result;
    for (const auto entry : entries)
        if (entry.state == Lattice::ContextResolutionState::Ambiguous)
            if (const auto param = exports.choice(entry);
                param != Lattice::InvalidExportId &&
                std::ranges::any_of(entries, [&](const auto& visible) { return visible.exportId == param; }))
                result.push_back(param);
    return result;
}

// An ambiguous role of objects, not of an export name: nothing to type or choose here.
bool objectRole(const ExportsView& exports, const Lattice::VisibleExport& entry) {
    if (entry.state != Lattice::ContextResolutionState::Ambiguous) return false;
    const auto name = exports.name(entry);
    for (const Lattice::NodeId candidate : exports.candidates(entry))
        for (const Lattice::ExportId id : exports.owned(candidate))
            if (exports.name(id) == name) return false;
    return true;
}

/// A param following another export shows the link and the value it gives: `&bg (#1b1b1f)`.
std::string withLink(const ExportsView& exports, Lattice::ExportId id, std::string value) {
    const auto* link = exports.link(id);
    if (!link) return value;
    const auto broken = link->target == Lattice::InvalidExportId ? " <err>broken</><mut>" : "";
    return std::format("&{}{} ({})", Lattice::TextMarkup::escape(link->name), broken, value);
}

/// What the configuration gives the params the user changed, from the package Serialization by agreement: its node
/// (type `Serializer`) has an action `overrides`. Empty without it.
using Configured = std::unordered_map<Lattice::ExportId, std::string>;
Configured configuredValues(const ExportsView& exports, const Lattice::TreeView& tree, Lattice::NodeId root) {
    Configured result;
    for (const Lattice::TreeEntry entry : tree.subtree(root)) {
        const auto type = tree.info(entry.id).type;
        if (type != "Serializer" && !type.ends_with("::Serializer")) continue;
        for (const auto id : exports.owned(entry.id)) {
            if (exports.name(id) != "overrides") continue;
            const auto resolved = exports.resolveExport(id);
            if (!resolved.invoke) continue;
            Lattice::ActionContext context;
            try {
                resolved.invoke(resolved.object, context, {});
            } catch (const std::exception&) { return result; }
            for (const auto& output : context.output())
                if (const auto* value = std::get_if<Lattice::Value>(&output); value && value->is<Lattice::Object>())
                    if (const auto params = value->get<Lattice::Object>().find("params");
                        params != value->get<Lattice::Object>().end() && params->second.is<Lattice::Object>())
                        for (const auto& [param, configured] : params->second.get<Lattice::Object>())
                            result.emplace(Lattice::ExportId(std::stoul(param)), configured.toString());
            return result;
        }
    }
    return result;
}

/// A value of the user's own, not the configuration's: ` ↺ #1b1b1f` — what `revert` brings back.
std::string withConfigured(const Configured& configured, Lattice::ExportId id) {
    const auto found = configured.find(id);
    return found == configured.end() ? std::string{}
                                     : std::format(" <wrn>↺</><mut> {}</>", Lattice::TextMarkup::escape(found->second));
}

/// An action forwarding its calls: ` = &rebuild`.
std::string actionLink(const ExportsView& exports, Lattice::ExportId id) {
    const auto* link = exports.link(id);
    return link ? std::format(" <mut>= &{}</>", Lattice::TextMarkup::escape(link->name)) : std::string{};
}

std::string formatUnchosen(const ExportsView& exports, std::string_view name, Lattice::ExportId id) {
    return std::format("<param>@</> {} <mut>=</> <err>ambiguous</><mut>{}</> <mut2>#{}</>", name,
                       Lattice::TextMarkup::escape(formatRules(exports.rules(id))), id);
}

/// `unchosen`: the param chooses among the candidates of an ambiguous role and has no choice yet.
std::string formatExport(const ExportsView& exports, const Lattice::VisibleExport& entry, std::string_view name,
                         bool style, const Configured& configured, bool unchosen = false) {
    if (entry.state == Lattice::ContextResolutionState::Ambiguous) {
        std::string candidates;
        for (Lattice::NodeId candidate : exports.candidates(entry)) {
            if (!candidates.empty()) candidates += ", ";
            candidates += std::format("#{}", candidate);
        }
        return std::format("<err>{}</> <mut>ambiguous: {}</>", name, candidates);
    }

    if (exports.kind(entry) == Lattice::ExportKind::Param) {
        const auto value = exports.value(entry);
        std::string formattedValue = value ? value->toString() : "unreadable";
        if (style && value && value->is<std::string>())
            formattedValue = withStylePreview(*value, std::move(formattedValue));
        if (unchosen) return formatUnchosen(exports, name, entry.exportId);
        formattedValue = withLink(exports, entry.exportId, std::move(formattedValue));
        return std::format("<param>@</> {} <mut>= {}{}</>{} <mut2>#{}</>", name, formattedValue,
                           Lattice::TextMarkup::escape(formatRules(exports.rules(entry.exportId))),
                           withConfigured(configured, entry.exportId), entry.exportId);
    }

    return std::format("<action>λ</> {}{}{} <mut2>#{}</>", name,
                       formatArguments(exports.argumentNames(entry), exports.requiredArguments(entry)),
                       actionLink(exports, entry.exportId), entry.exportId);
}

}

CLI::CLI(ExportsView exports, Lattice::TreeView tree, Lattice::StatusView statuses, Lattice::NodeId context)
    : exports_(exports), tree_(tree), statuses_(statuses) {
    commands_.setExports(exports_);
    commands_.setTree(tree_);
    commands_.setTheme(theme_);

    root_ = tree_.root(context);
    rootPath_ = tree_.path(root_);
}

void CLI::setTerminals(std::vector<Terminal*> terminals) {
    std::lock_guard lock(mutex_);
    std::erase_if(sessions_, [&](Session& session) {
        if (std::ranges::find(terminals, session.terminal) != terminals.end()) return false;
        if (session.forward) session.forward->remotes->input(session.forward->id, {.closed = true});
        session.terminal->detach();
        std::erase_if(requests_, [&](const Request& request) { return request.session == session.id; });
        return true;
    });
    for (Terminal* terminal : terminals) {
        if (std::ranges::find(sessions_, terminal, &Session::terminal) != sessions_.end()) continue;
        Lattice::NodeId initial = root_;
        std::string warning;
        if (const auto requested = terminal->initialPath(); !requested.empty()) {
            const auto resolved = Console::resolveTreePath(tree_, root_, requested);
            if (resolved != Lattice::InvalidNodeId)
                initial = resolved;
            else
                warning = TextFormatter::format(theme_, "<wrn>Path '{}' not found; starting at Root</>\n",
                                                Lattice::TextMarkup::escape(requested))
                              .render();
        }
        terminal->setCurrent(initial, tree_.path(initial));
        Session session{.id = nextSession_++, .terminal = terminal, .current = initial, .greeted = terminal->greeted()};
        if (!warning.empty()) session.replies.push_back({.text = std::move(warning)});
        sessions_.push_back(std::move(session));
    }
}

void CLI::forget(Remotes& remotes) {
    if (opened_ && opened_->remotes == &remotes) opened_.reset();
    std::lock_guard lock(mutex_);
    for (auto& session : sessions_)
        if (session.forward && session.forward->remotes == &remotes) {
            session.forward.reset();
            session.replies.push_back({.text = TextFormatter::format(theme_, "<err>the session is gone</>\n").render(),
                                       .current = session.current,
                                       .path = tree_.path(session.current),
                                       .status = std::string{}});
        }
}

void CLI::showSystemInfo(Lattice::ActionContext& context) const {
    namespace SystemInfo = Lattice::SystemInfo;
    context.emit(Lattice::Value{SystemInfo::Output::format(SystemInfo::collectMachineInfo(), theme_).render()});
}

void CLI::showLogo(Lattice::ActionContext& context) const {
    // Output of the command, not a log line: only the terminal that asked shows it.
    constexpr std::string_view logo = R"(<a2>
    __    ___  ____________________________   ________    ____
   / /   /   |/_  __/_  __/  _/ ____/ ____/  / ____/ /   /  _/
  / /   / /| | / /   / /  / // /   / __/    / /   / /    / /
 / /___/ ___ |/ /   / / _/ // /___/ /___   / /___/ /____/ /
/_____/_/  |_/_/   /_/ /___/\____/_____/   \____/_____/___/
</>)";
    context.emit(Lattice::Value{TextFormatter::format(theme_, "{}", logo).render()});
}

void CLI::showList(Lattice::ActionContext& context) const {
    for (Lattice::NodeId child : tree_.children(context.node())) {
        auto line = std::format("<h>{}</>", tree_.label(child));
        if (const auto status = statuses_.status(child)) line += " " + statusMark(*status);
        context.emit(Lattice::Value{TextFormatter::format(theme_, "{}", line).render()});
    }
}

void CLI::showHelp(Lattice::ActionContext& context) const {
    const auto entries = exports_.available(context.node());

    // An ambiguous role with a visible choice param is shown on the param's line.
    const auto unchosen = unchosenChoices(exports_, context.node());

    Lattice::TreeFormatter output(std::format("Context {}", tree_.path(context.node())), theme_);
    const auto configured = configuredValues(exports_, tree_, root_);
    const auto appendSection = [&](bool global) {
        for (const auto entry : entries) {
            if (entry.global != global) continue;
            if (entry.state == Lattice::ContextResolutionState::Ambiguous &&
                (std::ranges::contains(unchosen, exports_.choice(entry)) || objectRole(exports_, entry)))
                continue;

            std::string names{exports_.name(entry)};
            if (entry.exportId != Lattice::InvalidExportId) {
                bool first = true;
                for (const auto candidate : entries) {
                    if (candidate.global != global || candidate.exportId != entry.exportId) continue;
                    if (candidate.role == entry.role) break;
                    first = false;
                    break;
                }
                if (!first) continue;

                for (const auto alias : entries) {
                    if (alias.global != global || alias.exportId != entry.exportId || alias.role == entry.role)
                        continue;
                    names += " | ";
                    names += exports_.name(alias);
                }
            }

            output.node(formatExport(exports_, entry, names, styleParam(tree_, entry.owner, names), configured,
                                     std::ranges::contains(unchosen, entry.exportId)),
                        1);
        }
    };

    output.node("<a><b>Global<//>", 0);
    appendSection(true);

    bool hasLocal = false;
    for (const auto entry : entries) hasLocal = hasLocal || !entry.global;
    if (hasLocal) {
        output.node("<a2><b>Local<//>", 0);
        appendSection(false);
    }

    context.emit(Lattice::Value{output.format().render()});
}

void CLI::showTree(Lattice::ActionContext& context, std::optional<std::string> pattern) const {
    const std::string needle = pattern.value_or("");
    // Matching nodes and their ancestors up to the context node.
    std::unordered_set<Lattice::NodeId> shown;
    for (const Lattice::TreeEntry entry : tree_.subtree(context.node())) {
        const auto info = tree_.info(entry.id);
        if (!containsText(tree_.label(entry.id), needle) && !containsText(info.type, needle) &&
            !containsText(info.implementation, needle))
            continue;
        for (Lattice::NodeId node = entry.id; node != context.node() && shown.insert(node).second;)
            node = tree_.parent(node);
    }

    Lattice::TreeFormatter logTree(tree_.label(context.node()), theme_);
    for (const Lattice::TreeEntry entry : tree_.subtree(context.node()))
        if (entry.id != context.node() && shown.contains(entry.id))
            logTree.node(formatTreeNode(tree_.info(entry.id), statuses_.status(entry.id)), entry.depth - 1);

    context.emit(Lattice::Value{logTree.format().render()});
}

void CLI::showExports(Lattice::ActionContext& context, std::optional<std::string> pattern) const {
    const std::string needle = pattern.value_or("");
    Lattice::TreeFormatter output(tree_.label(context.node()), theme_);
    const auto configured = configuredValues(exports_, tree_, root_);

    const auto formatOwned = [&](Lattice::NodeId owner, Lattice::ExportId id) {
        const std::string_view name = exports_.name(id);
        if (exports_.kind(id) == Lattice::ExportKind::Param) {
            if (std::ranges::contains(unchosenChoices(exports_, owner), id)) return formatUnchosen(exports_, name, id);
            const auto value = exports_.value(id);
            std::string text = value ? value->toString() : "unreadable";
            // Color params get a preview dot, as in help.
            if (value && value->is<std::string>() && styleParam(tree_, owner, name))
                text = withStylePreview(*value, std::move(text));
            text = withLink(exports_, id, std::move(text));
            return std::format("<param>@</> {} <mut>= {}{}</>{} <mut2>#{}</>", name, text,
                               Lattice::TextMarkup::escape(formatRules(exports_.rules(id))),
                               withConfigured(configured, id), id);
        }
        return std::format("<action>λ</> {}{}{} <mut2>#{}</>", name,
                           formatArguments(exports_.argumentNames(id), exports_.requiredArguments(id)),
                           actionLink(exports_, id), id);
    };
    // Global exports are listed once, at the root; owners show only their local ones.
    const auto local = [&](Lattice::NodeId node) {
        const bool all = containsText(tree_.label(node), needle);
        std::vector<Lattice::ExportId> result;
        for (Lattice::ExportId id : exports_.owned(node))
            if (!exports_.global(id) && (all || containsText(exports_.name(id), needle))) result.push_back(id);
        return result;
    };
    if (tree_.parent(context.node()) == Lattice::InvalidNodeId)
        for (const Lattice::TreeEntry entry : tree_.subtree(context.node()))
            for (Lattice::ExportId id : exports_.owned(entry.id))
                if (exports_.global(id) && containsText(exports_.name(id), needle))
                    output.node(formatOwned(entry.id, id), 0);

    // A node is shown only when it or a descendant owns exports.
    const auto owns = [&](auto&& self, Lattice::NodeId node) -> bool {
        if (!local(node).empty()) return true;
        for (Lattice::NodeId child : tree_.children(node))
            if (self(self, child)) return true;
        return false;
    };
    const auto append = [&](auto&& self, Lattice::NodeId node, size_t depth) -> void {
        if (depth > 0) output.node(std::format("<h>{}</> <mut2>#{}</>", tree_.label(node), node), depth - 1);
        for (Lattice::ExportId id : local(node)) output.node(formatOwned(node, id), depth);
        for (Lattice::NodeId child : tree_.children(node))
            if (owns(owns, child)) self(self, child, depth + 1);
    };
    append(append, context.node(), 0);

    context.emit(Lattice::Value{output.format().render()});
}

void CLI::changeDirectory(Lattice::ActionContext& context, std::string path) const {
    const Lattice::NodeId target = Console::resolveTreePath(tree_, context.node(), path);
    if (target == Lattice::InvalidNodeId) throw Lattice::Exception<CLI>("Path '{}' not found", path);

    context.setNode(target);
}

namespace {
// A host-local command session. It captures output and navigation, never terminal I/O.
class CommandTerminal final : public Terminal {
public:
    std::string output;
    std::string path;
    std::optional<Menu> menu;

protected:
    // The real terminal decides on the I/O thread whether it can show the menu.
    bool onMenu(const Menu& value) override {
        menu = value;
        return true;
    }
    void onAttach() override {}
    void onDetach() override {}
    Input onPoll() override { return {}; }
    void onWrite(std::string_view text) override { output += text; }
    void onPathChanged(std::string value) override { path = std::move(value); }
};
}

void CLI::processCommands() {
    if (processing_) return;
    processing_ = true;
    struct Guard {
        bool& active;
        ~Guard() { active = false; }
    } guard{processing_};
    // A bounded batch keeps one busy console from monopolizing the host checkpoint.
    for (size_t count = 0; count < 32 && !stop_; ++count) {
        Request request;
        Lattice::NodeId current;
        bool greeted = true;
        {
            std::lock_guard lock(mutex_);
            if (requests_.empty()) break;
            request = std::move(requests_.front());
            requests_.pop_front();
            const auto session = std::ranges::find(sessions_, request.session, &Session::id);
            if (session == sessions_.end()) continue;
            current = session->current;
            greeted = session->greeted;
        }
        if (!tree_.contains(current)) current = root_;
        if (request.progress) {
            pollProgress(request);
            continue;
        }
        if (request.remote != Remote::None) {
            serveForward(request);
            continue;
        }
        if (request.complete) {
            Reply reply{.completion = Terminal::Completion{request.line, commands_.complete(current, request.line)}};
            std::lock_guard lock(mutex_);
            if (const auto session = std::ranges::find(sessions_, request.session, &Session::id);
                session != sessions_.end() && !stop_)
                session->replies.push_back(std::move(reply));
            continue;
        }
        CommandTerminal terminal;
        terminal.setCurrent(current, tree_.path(current));
        terminal.attach();
        std::optional<Async::Job> watched;
        std::string unwatched;
        running_ = true;
        if (request.startup) {
            if (greeted && exports_.resolve(exports_.role("logo"), current)) commands_.execute(terminal, "logo");
        } else {
            // `a; b && c`; `<command> --watch`: the command, then the progress of the job it started.
            constexpr std::string_view WatchFlag = "--watch";
            bool succeeded = true;
            for (const auto& link : splitChain(request.line)) {
                if (link.command.empty() || (link.afterSuccess && !succeeded)) continue;
                auto [command, filters] = splitPipeline(link.command);
                const bool watch = command.ends_with(WatchFlag);
                if (watch) command = trim(command.substr(0, command.size() - WatchFlag.size()));
                const size_t mark = terminal.output.size();
                auto executed = commands_.execute(terminal, command);
                // `| grep …`: filters see only this command's output.
                for (const auto filter : filters) {
                    auto filtered = applyFilter(filter, std::string_view(terminal.output).substr(mark));
                    terminal.output.resize(mark);
                    if (!filtered) {
                        terminal.output +=
                            TextFormatter::format(theme_, "<err>{}</>\n", Lattice::TextMarkup::escape(filtered.error()))
                                .render();
                        executed.ok = false;
                        break;
                    }
                    if (!filtered->empty() && filtered->back() != '\n') *filtered += '\n';
                    terminal.output += *filtered;
                }
                succeeded = executed.ok;
                if (watch && executed.ok) {
                    if (executed.job)
                        watched = std::move(executed.job);
                    else
                        unwatched = "Nothing to watch: the command started no job";
                }
            }
        }
        running_ = false;
        {
            std::lock_guard lock(mutex_);
            const auto session = std::ranges::find(sessions_, request.session, &Session::id);
            if (session == sessions_.end() || stop_) { // Removed or stopped during the command.
                closeOpened();
                continue;
            }
            session->current = terminal.current();
            --session->pending;
            if (opened_) session->forward = std::exchange(opened_, {});
            if (watched) {
                const auto now = std::chrono::steady_clock::now();
                session->watch = Session::Watch{.job = std::move(*watched), .next = now, .sampled = now};
            }
            if (!unwatched.empty())
                terminal.output +=
                    TextFormatter::format(theme_, "<err>{}</>\n", Lattice::TextMarkup::escape(unwatched)).render();
            session->replies.push_back(
                {std::move(terminal.output), terminal.current(), std::move(terminal.path), std::move(terminal.menu)});
        }
    }
}

void CLI::openSession(Lattice::ActionContext& context, Remotes& remotes, std::string node) {
    if (!running_) throw Lattice::Exception<CLI>("A session needs a terminal of this CLI");
    // `session a; session b`: the last one stays, the one before it ends there.
    closeOpened();
    opened_ = Session::Forward{
        .remotes = &remotes, .id = remotes.open(node), .name = node, .next = std::chrono::steady_clock::now()};
    context.emit(Lattice::Value{
        TextFormatter::format(theme_, "<mut>session on {}: `exit` comes back</>", Lattice::TextMarkup::escape(node))
            .render()});
}

void CLI::closeOpened() {
    if (opened_) opened_->remotes->input(opened_->id, {.closed = true});
    opened_.reset();
}

void CLI::serveForward(const Request& request) {
    Session::Forward forward;
    Lattice::NodeId current;
    {
        std::lock_guard lock(mutex_);
        const auto session = std::ranges::find(sessions_, request.session, &Session::id);
        if (session == sessions_.end() || !session->forward) return;
        forward = *session->forward;
        current = session->current;
    }
    std::vector<Reply> replies;
    std::optional<std::string> ended;
    try {
        using Kind = RemoteOutput::Kind;
        switch (request.remote) {
        case Remote::Line: forward.remotes->input(forward.id, {.line = request.line}); break;
        case Remote::Complete: forward.remotes->input(forward.id, {.complete = request.line}); break;
        case Remote::Close:
            forward.remotes->input(forward.id, {.closed = true});
            ended = "";
            break;
        case Remote::Poll:
            for (auto& output : forward.remotes->poll(forward.id)) switch (output.kind) {
                case Kind::Text: replies.push_back({.text = std::move(output.text)}); break;
                case Kind::Path:
                    replies.push_back({.current = current, .path = forward.name + ":" + output.text});
                    break;
                case Kind::Status: replies.push_back({.status = std::move(output.text)}); break;
                case Kind::Menu: replies.push_back({.menu = std::move(output.menu)}); break;
                case Kind::Completion: replies.push_back({.completion = std::move(output.completion)}); break;
                case Kind::Closed: ended = std::move(output.text); break;
                }
            break;
        case Remote::None: break;
        }
    } catch (const std::exception& failure) { ended = failure.what(); }

    std::lock_guard lock(mutex_);
    const auto session = std::ranges::find(sessions_, request.session, &Session::id);
    if (session == sessions_.end() || !session->forward || stop_) return;
    if (request.remote == Remote::Poll) {
        session->forward->polling = false;
        session->forward->next = std::chrono::steady_clock::now() + std::chrono::milliseconds{30};
    }
    for (auto& reply : replies) session->replies.push_back(std::move(reply));
    if (!ended) return;
    // Back on this node: its prompt again, with why when the other side ended it.
    session->forward.reset();
    auto text = ended->empty()
                    ? std::string{}
                    : TextFormatter::format(theme_, "<err>{}</>\n", Lattice::TextMarkup::escape(*ended)).render();
    text += TextFormatter::format(theme_, "<mut>back on this node</>\n").render();
    session->replies.push_back(
        {.text = std::move(text), .current = current, .path = tree_.path(current), .status = std::string{}});
}

void CLI::pollProgress(const Request& request) {
    std::lock_guard lock(mutex_);
    const auto session = std::ranges::find(sessions_, request.session, &Session::id);
    if (session == sessions_.end() || !session->watch || stop_) return;
    auto& watch = *session->watch;
    // Статус раньше снимка: у законченной работы снимок уже итоговый.
    const auto status = watch.job.completion().status();
    const auto progress = Progress::from(watch.job.progress());
    Reply reply{.status = std::string{}};
    if (status != Async::Completion::Status::Pending) {
        if (status == Async::Completion::Status::Failed) {
            std::string error = "failed";
            try {
                watch.job.completion().requireReady();
            } catch (const std::exception& failure) { error = failure.what(); }
            reply.text = TextFormatter::format(theme_, "<err>{}</>\n", Lattice::TextMarkup::escape(error)).render();
        } else if (progress.total)
            reply.text = progress.line(theme_) + '\n';
        session->watch.reset();
    } else {
        const auto now = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(now - watch.sampled).count();
        if (seconds > 0.0 && progress.done >= watch.done) {
            const double rate = double(progress.done - watch.done) / seconds;
            watch.rate = watch.rate > 0.0 ? 0.7 * watch.rate + 0.3 * rate : rate;
        }
        watch.done = progress.done;
        watch.sampled = now;
        watch.polling = false;
        watch.next = now + std::chrono::milliseconds(100);
        reply.status = progress.line(theme_, watch.rate);
    }
    session->replies.push_back(std::move(reply));
}

void CLI::run(const std::function<void()>& idle) {
    struct Output {
        std::mutex mutex;
        std::deque<std::string> lines;
    };

    // A logger callback already copied by another thread may outlive its registration.
    // It owns only this mailbox, never the CLI or a physical terminal.
    auto output = std::make_shared<Output>();
    const auto writer = LogSystem::setConsoleWriter([output](std::string_view text) {
        std::lock_guard lock(output->mutex);
        output->lines.emplace_back(text);
    });
    struct WriterGuard {
        decltype(writer) token;
        ~WriterGuard() { LogSystem::resetConsoleWriter(token); }
    } writerGuard{writer};
    const auto flushLogs = [&] {
        std::deque<std::string> lines;
        {
            std::lock_guard lock(output->mutex);
            lines.swap(output->lines);
        }
        std::lock_guard lock(mutex_);
        for (auto& session : sessions_) {
            if (!session.terminal->receiveLogs()) continue;
            for (const auto& line : lines) session.terminal->write(line);
        }
    };
    while (!stop_) {
        // All runtime access is in processCommands(), called by the host's maintain.
        // When CLI itself is the host service, idle() drives that checkpoint too.
        idle();
        flushLogs();
        {
            std::lock_guard lock(mutex_);
            if (!pollTerminals() && !stayOpen_.load()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    flushLogs();
    std::lock_guard lock(mutex_);
    requests_.clear();
    for (auto& session : sessions_) {
        for (auto& reply : session.replies) {
            reply.menu.reset();
            deliver(*session.terminal, reply);
        }
        session.replies.clear();
        session.pending = 0;
        session.terminal->detach();
    }
}

void CLI::deliver(Terminal& terminal, Reply& reply) {
    if (!reply.path.empty()) terminal.setCurrent(reply.current, std::move(reply.path));
    if (reply.status) terminal.setStatus(std::move(*reply.status));
    if (reply.completion) terminal.complete(std::move(*reply.completion));
    if (!reply.text.empty()) terminal.write(reply.text);
    if (!reply.menu || terminal.openMenu(*reply.menu)) return;
    std::string options;
    for (const auto& option : reply.menu->options) options += (options.empty() ? "" : ", ") + option;
    terminal.write(TextFormatter::format(
                       theme_, "{} <mut>= {} ∈ {{{}}}</>\n",
                       Lattice::TextMarkup::escape(reply.menu->name.empty() ? reply.menu->command : reply.menu->name),
                       Lattice::TextMarkup::escape(reply.menu->current), Lattice::TextMarkup::escape(options))
                       .render());
}

bool CLI::pollTerminals() {
    bool active = false;
    for (auto& session : sessions_) {
        auto& terminal = *session.terminal;
        if (!session.started) {
            terminal.attach();
            session.started = true;
            requests_.push_back({session.id, {}, true});
            ++session.pending;
        }
        for (auto& reply : session.replies) deliver(terminal, reply);
        session.replies.clear();
        if (auto& watch = session.watch; watch && !watch->polling && std::chrono::steady_clock::now() >= watch->next) {
            watch->polling = true;
            requests_.push_back({.session = session.id, .progress = true});
        }
        if (auto& forward = session.forward;
            forward && !forward->polling && std::chrono::steady_clock::now() >= forward->next) {
            forward->polling = true;
            requests_.push_back({.session = session.id, .remote = Remote::Poll});
        }
        if (!session.closed && session.forward) {
            // Forwarded: what is typed goes to the other node; `exit` and the end of input come back.
            auto input = terminal.poll();
            if (input.line) {
                const auto remote = trim(*input.line) == "exit" ? Remote::Close : Remote::Line;
                requests_.push_back({.session = session.id, .line = std::move(*input.line), .remote = remote});
            }
            if (input.complete)
                requests_.push_back(
                    {.session = session.id, .line = std::move(*input.complete), .remote = Remote::Complete});
            if (input.closed) requests_.push_back({.session = session.id, .remote = Remote::Close});
            session.closed = input.closed;
        } else if (!session.closed) {
            auto input = terminal.poll();
            if (input.line) {
                if (terminal.detachable() && trim(*input.line) == "exit") {
                    session.closed = true;
                } else {
                    requests_.push_back({session.id, std::move(*input.line)});
                    ++session.pending;
                }
            }
            if (input.complete && !session.closed)
                requests_.push_back({.session = session.id, .line = std::move(*input.complete), .complete = true});
            session.closed = session.closed || input.closed;
        }
        // Drain accepted commands, replies and the end of a forwarded session before handling EOF.
        if (session.closed && !session.pending && !session.forward)
            terminal.detach();
        else
            active = true;
    }
    return active;
}

}
