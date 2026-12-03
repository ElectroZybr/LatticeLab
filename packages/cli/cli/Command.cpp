#include <algorithm>
#include <charconv>
#include <exception>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "Command.hpp"
#include "Filter.hpp"
#include "PackageFormat.hpp"
#include "Progress.hpp"
#include "ValueParser.hpp"
#include <lattice-logger/Logger.hpp>

namespace Console {
namespace {

std::optional<Lattice::ExportId> parseExportId(std::string_view command) {
    if (command.size() < 2 || command.front() != '#') return std::nullopt;

    Lattice::ExportId id = Lattice::InvalidExportId;
    const char* begin = command.data() + 1;
    const char* end = command.data() + command.size();
    const auto [position, error] = std::from_chars(begin, end, id);
    if (error != std::errc{} || position != end) return std::nullopt;
    return id;
}

std::string number(double value) { return Lattice::Value{value}.toString(); }

}

std::string formatRules(const Lattice::ParamRules& rules) {
    std::string result;
    if (rules.min && rules.max) result += std::format(" [{}..{}]", number(*rules.min), number(*rules.max));
    if (!rules.choices.empty()) {
        result += " ∈ {";
        for (size_t i = 0; i < rules.choices.size(); ++i) result += (i ? ", " : "") + rules.choices[i].toString();
        result += "}";
    }
    if (rules.maxLength) result += std::format(" ≤ {} chars", *rules.maxLength);
    return result;
}

void CommandDispatcher::refused(Terminal& terminal, std::string_view name, std::string_view input,
                                const Lattice::ParamRejection& rejection, const Lattice::ParamRules& rules) const {
    reply(terminal, Level::Warning, std::format("Cannot set '{}': {}", name, rejection.message));
    using Lattice::TextMarkup::escape;
    std::string details;
    // The part of the input at fault, under the input as it was typed.
    if (rejection.begin < rejection.end && rejection.end <= input.size()) {
        const std::string indent(4 + name.size() + 1, ' ');
        details +=
            std::format("    <mut>{}</> {}<err><b>{}</></>{}\n", escape(name), escape(input.substr(0, rejection.begin)),
                        escape(input.substr(rejection.begin, rejection.end - rejection.begin)),
                        escape(input.substr(rejection.end)));
        details += std::format("{}{}<err>^{}</>\n", indent, std::string(rejection.begin, ' '),
                               std::string(rejection.end - rejection.begin - 1, '~'));
    }
    if (!rejection.expected.empty()) {
        std::string expected;
        for (const auto& item : rejection.expected) expected += (expected.empty() ? "" : ", ") + escape(item);
        details += std::format("    <mut>expected:</> {}\n", expected);
    }
    // Range and choice refusals name what is allowed already.
    const bool named = rejection.code == Lattice::ParamError::Range || rejection.code == Lattice::ParamError::Choice;
    if (const auto allowed = formatRules(rules); !allowed.empty() && !named)
        details += std::format("    <mut>allowed:</>{}\n", escape(allowed));
    if (!details.empty()) terminal.write(TextFormatter::format(*theme_, "{}", details).render());
}

void CommandDispatcher::reply(Terminal& terminal, Level level, std::string_view text) const {
    TextFormatter message;
    message.append(text);
    terminal.write(TextFormatter::format(*theme_, "{} <mut><b>[<light>CLI</>]<//> {}</>", LogStyle::get(level).style,
                                         message.markup())
                       .render() +
                   '\n');
}

void CommandDispatcher::reply(Terminal& terminal, std::string_view text) const { reply(terminal, Level::Info, text); }

CommandDispatcher::Target CommandDispatcher::resolve(Lattice::NodeId current, std::string_view selector) const {
    Target target{.node = current, .name = selector};
    if (const size_t slash = selector.rfind('/'); slash != std::string_view::npos) {
        const std::string_view path = selector.substr(0, slash);
        target.node = resolveTreePath(tree_, current, path.empty() ? "/" : path);
        if (target.node == Lattice::InvalidNodeId) {
            target.error = std::format("Path '{}' not found", path);
            return target;
        }
        target.name = selector.substr(slash + 1);
    }

    if (target.name.starts_with('#')) {
        const auto id = parseExportId(target.name);
        if (!id) {
            target.error = std::format("Invalid export id '{}'", target.name);
            return target;
        }
        target.resolved = exports_.resolveExport(*id);
        if (target.resolved) target.name = exports_.name(*id);
    } else {
        // Only visible names: `role()` would register every unknown word as a role.
        for (const auto entry : exports_.available(target.node))
            if (exports_.name(entry) == target.name) {
                target.resolved = exports_.resolve(entry.role, target.node);
                break;
            }
    }
    return target;
}

void CommandDispatcher::completeSelector(Lattice::NodeId current, std::string_view word, bool exports,
                                         std::vector<std::string>& result) const {
    const size_t slash = word.rfind('/');
    const std::string_view dir = slash == std::string_view::npos ? std::string_view{} : word.substr(0, slash + 1);
    const std::string_view stem = word.substr(dir.size());
    if (stem.starts_with('#')) return;
    const Lattice::NodeId node = dir.empty() ? current : resolveTreePath(tree_, current, dir);
    if (node == Lattice::InvalidNodeId) return;

    for (Lattice::NodeId child : tree_.children(node))
        if (const auto label = tree_.label(child); startsWithText(label, stem))
            result.push_back(std::format("{}{}/", dir, label));
    if (!exports) return;
    for (const auto entry : exports_.available(node))
        if (const auto name = exports_.name(entry); startsWithText(name, stem))
            result.push_back(std::format("{}{}", dir, name));
}

std::vector<std::string> CommandDispatcher::complete(Lattice::NodeId current, std::string_view text) const {
    // Only the last command of a chain or a pipeline is being typed.
    const auto link = splitChain(text).back().command;
    const auto pipeline = splitPipeline(link);
    const std::string_view part = pipeline.filters.empty() ? pipeline.command : pipeline.filters.back();
    const std::string_view typed = text.substr(part.data() - text.data());
    const size_t separator = typed.find_first_of(" \t");

    std::vector<std::string> words;
    std::string_view word = typed;
    if (!pipeline.filters.empty()) {
        if (separator == std::string_view::npos)
            for (const auto name : filterNames())
                if (startsWithText(name, typed)) words.emplace_back(name);
    } else if (separator == std::string_view::npos) {
        completeSelector(current, typed, true, words);
    } else {
        const std::string_view selector = typed.substr(0, separator);
        word = typed.substr(std::min(typed.find_first_not_of(" \t", separator), typed.size()));
        if (selector == "cd") {
            completeSelector(current, word, false, words);
        } else if (selector == "reset") {
            if (word.find_first_of(" \t") == std::string_view::npos) completeSelector(current, word, true, words);
        } else if (const auto target = resolve(current, selector); target.resolved.set) {
            // A value of a param: its choices.
            for (const auto& option : exports_.rules(target.resolved.id).choices)
                if (auto value = option.toString(); startsWithText(value, word)) words.push_back(std::move(value));
        }
    }

    std::ranges::sort(words);
    words.erase(std::ranges::unique(words).begin(), words.end());
    // Matches in the typed case first: the first one is the hint.
    std::ranges::stable_partition(words, [&](const std::string& candidate) { return candidate.starts_with(word); });
    std::vector<std::string> lines;
    for (const auto& candidate : words)
        if (candidate.size() > word.size())
            lines.push_back(std::string(text.substr(0, word.data() - text.data())) + candidate);
    return lines;
}

CommandDispatcher::Executed CommandDispatcher::execute(Terminal& terminal, std::string_view command) const {
    command = trim(command);
    if (command.empty()) return {true};

    const size_t separator = command.find_first_of(" \t");
    std::string_view selector = command.substr(0, separator);
    std::string_view argument =
        separator == std::string_view::npos ? std::string_view{} : trim(command.substr(separator + 1));

    const bool reset = selector == "reset";
    if (reset) {
        selector = argument;
        argument = {};
    }

    try {
        auto [node, resolved, name, error] = resolve(terminal.current(), selector);
        if (!error.empty()) {
            reply(terminal, Level::Warning, error);
            return {};
        }
        if (!resolved) {
            reply(terminal, Level::Warning, std::format("Unknown command '{}'", selector));
            return {};
        }

        if (reset) {
            if (!resolved.set) {
                reply(terminal, Level::Warning, "reset expects a parameter");
                return {};
            }
            exports_.reset(resolved);
            reply(terminal, std::format("Override '{}' removed; current value is unchanged", name));
            return {true, resolved.id};
        }

        if (resolved.invoke) {
            const auto sourceArguments = parseArguments(argument);
            if (!sourceArguments) {
                reply(terminal, Level::Warning, "Invalid quoted argument");
                return {};
            }

            if (sourceArguments->size() < resolved.requiredArguments ||
                sourceArguments->size() > resolved.argumentTypes.size()) {
                const auto usage = argumentUsage(resolved.argumentNames, resolved.requiredArguments);
                reply(terminal, Level::Warning,
                      std::format("Usage: {}{}{}, received {} argument(s)", name, usage.empty() ? "" : " ", usage,
                                  sourceArguments->size()));
                return {};
            }

            std::vector<Lattice::Value> arguments;
            arguments.reserve(sourceArguments->size());

            for (size_t index = 0; index < sourceArguments->size(); ++index) {
                auto value = parseValue((*sourceArguments)[index], resolved.argumentTypes[index]);
                if (!value) {
                    reply(terminal, Level::Warning,
                          std::format("Invalid {} for '{}': '{}'", resolved.argumentNames[index], name,
                                      (*sourceArguments)[index]));
                    return {};
                }
                arguments.push_back(std::move(*value));
            }

            Lattice::ActionContext context{node};
            resolved.invoke(resolved.object, context, arguments);

            if (!tree_.contains(context.node()))
                throw Lattice::Exception<CommandDispatcher>("Action '{}' selected missing node #{}", name,
                                                            context.node());

            if (context.node() != node) terminal.setCurrent(context.node(), tree_.path(context.node()));

            std::string output;
            std::optional<Async::Job> job;
            for (const Lattice::ActionOutput& item : context.output()) {
                if (const auto* value = std::get_if<Lattice::Value>(&item)) {
                    if (const auto progress = Progress::from(*value))
                        output += progress->line(*theme_);
                    else if (const auto formatted = formatPackageValue(*value, *theme_))
                        output += *formatted;
                    else
                        output += value->toString();
                    output += '\n';
                    continue;
                }

                const auto& view = std::get<Lattice::ActionView>(item);
                if (view.is<Async::Job>()) { // the work the action started: copied while its owner holds it
                    job = view.as<Async::Job>();
                    continue;
                }
                output += std::format("Unsupported action view '{}'\n", view.type());
            }
            if (!output.empty()) terminal.write(output);
            return {true, resolved.id, std::move(job)};
        }

        if (!resolved.get) {
            reply(terminal, Level::Warning, std::format("Export '{}' is not readable", name));
            return {};
        }

        const Lattice::Value current = resolved.get(resolved.object);
        if (argument.empty()) {
            // A choice without a value: pick it from a list.
            const auto rules = exports_.rules(resolved.id);
            if (!rules.choices.empty()) {
                Terminal::Menu menu{
                    .command = std::string(selector), .name = std::string(name), .current = current.toString()};
                for (const auto& option : rules.choices) {
                    if (option.toString() == menu.current) menu.selected = menu.options.size();
                    menu.options.push_back(option.toString());
                }
                if (terminal.openMenu(menu)) return {true, resolved.id};
            }
            reply(terminal, std::format("{} = {}{}", name, current.toString(), formatRules(rules)));
            return {true, resolved.id};
        }

        // `&name` links the param to another export (ExportsView::set): it is not a value of the param's type.
        const auto value = argument.starts_with('&') ? std::optional{Lattice::Value{std::string(argument)}}
                                                     : parseValue(argument, current);
        if (!value || !resolved.set) {
            reply(terminal, Level::Warning, std::format("Cannot assign '{}' to '{}'", argument, name));
            return {};
        }

        if (const auto result = exports_.set(resolved, *value); !result) {
            refused(terminal, name, argument, result.rejection(), exports_.rules(resolved.id));
            return {};
        }
        reply(terminal, std::format("{} = {}", name, resolved.get(resolved.object).toString()));
        return {true, resolved.id};
    } catch (const std::exception& error) {
        reply(terminal, Level::Error, std::format("Command failed: {}", error.what()));
        return {};
    }
}

}
