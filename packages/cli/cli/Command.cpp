#include <charconv>
#include <exception>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "Command.hpp"
#include "ValueParser.hpp"
#include <lattice-logger/Logger.hpp>

namespace Console {
namespace {

std::optional<Lattice::ExportId> parseExportId(std::string_view command) {
    if (command.size() < 2 || command.front() != '#')
        return std::nullopt;

    Lattice::ExportId id = Lattice::InvalidExportId;
    const char* begin = command.data() + 1;
    const char* end = command.data() + command.size();
    const auto [position, error] = std::from_chars(begin, end, id);
    if (error != std::errc{} || position != end)
        return std::nullopt;
    return id;
}

std::string number(double value) {
    return Lattice::Value{value}.toString();
}

}

std::string formatRules(const Lattice::ParamRules& rules) {
    std::string result;
    if (rules.min && rules.max)
        result += std::format(" [{}..{}]", number(*rules.min), number(*rules.max));
    if (!rules.choices.empty()) {
        result += " ∈ {";
        for (size_t i = 0; i < rules.choices.size(); ++i)
            result += (i ? ", " : "") + rules.choices[i].toString();
        result += "}";
    }
    if (rules.maxLength)
        result += std::format(" ≤ {} chars", *rules.maxLength);
    return result;
}

void CommandDispatcher::refused(
    Terminal& terminal,
    std::string_view name,
    std::string_view input,
    const Lattice::ParamRejection& rejection,
    const Lattice::ParamRules& rules
) const {
    reply(terminal, Level::Warning, std::format("Cannot set '{}': {}", name, rejection.message));
    using Lattice::TextMarkup::escape;
    std::string details;
    // The part of the input at fault, under the input as it was typed.
    if (rejection.begin < rejection.end && rejection.end <= input.size()) {
        const std::string indent(4 + name.size() + 1, ' ');
        details += std::format("    <mut>{}</> {}<err><b>{}</></>{}\n", escape(name),
            escape(input.substr(0, rejection.begin)),
            escape(input.substr(rejection.begin, rejection.end - rejection.begin)),
            escape(input.substr(rejection.end)));
        details += std::format("{}{}<err>^{}</>\n", indent, std::string(rejection.begin, ' '),
            std::string(rejection.end - rejection.begin - 1, '~'));
    }
    if (!rejection.expected.empty()) {
        std::string expected;
        for (const auto& item : rejection.expected)
            expected += (expected.empty() ? "" : ", ") + escape(item);
        details += std::format("    <mut>expected:</> {}\n", expected);
    }
    // Range and choice refusals name what is allowed already.
    const bool named = rejection.code == Lattice::ParamError::Range || rejection.code == Lattice::ParamError::Choice;
    if (const auto allowed = formatRules(rules); !allowed.empty() && !named)
        details += std::format("    <mut>allowed:</>{}\n", escape(allowed));
    if (!details.empty())
        terminal.write(TextFormatter::format(*theme_, "{}", details).render());
}

void CommandDispatcher::reply(Terminal& terminal, Level level, std::string_view text) const {
    TextFormatter message;
    message.append(text);
    terminal.write(TextFormatter::format(*theme_, "{} <mut><b>[<light>CLI</>]<//> {}</>",
        LogStyle::get(level).style, message.markup()).render() + '\n');
}

void CommandDispatcher::reply(Terminal& terminal, std::string_view text) const {
    reply(terminal, Level::Info, text);
}

void CommandDispatcher::execute(
    Terminal& terminal,
    std::string_view command
) const {
    command = trim(command);
    if (command.empty())
        return;

    const size_t separator = command.find_first_of(" \t");
    std::string_view selector = command.substr(0, separator);
    std::string_view argument = separator == std::string_view::npos
        ? std::string_view{}
        : trim(command.substr(separator + 1));

    const bool reset = selector == "reset";
    if (reset) {
        selector = argument;
        argument = {};
    }

    try {
        Lattice::ResolvedExport resolved;
        std::string_view name = selector;
        if (selector.starts_with('#')) {
            const auto id = parseExportId(selector);
            if (!id) {
                reply(terminal, Level::Warning, std::format("Invalid export id '{}'", selector));
                return;
            }
            resolved = exports_.resolveExport(*id);
            if (resolved)
                name = exports_.name(*id);
        } else {
            resolved = exports_.resolve(exports_.role(selector), terminal.current());
        }

        if (!resolved) {
            reply(terminal, Level::Warning, std::format("Unknown command '{}'", selector));
            return;
        }

        if (reset) {
            if (!resolved.set) {
                reply(terminal, Level::Warning, "reset expects a parameter");
                return;
            }
            exports_.reset(resolved);
            reply(terminal, std::format("Override '{}' removed; current value is unchanged", name));
            return;
        }

        if (resolved.invoke) {
            const auto sourceArguments = parseArguments(argument);
            if (!sourceArguments) {
                reply(terminal, Level::Warning, "Invalid quoted argument");
                return;
            }

            if (
                sourceArguments->size() < resolved.requiredArguments ||
                sourceArguments->size() > resolved.argumentTypes.size()
            ) {
                const std::string expected =
                    resolved.requiredArguments == resolved.argumentTypes.size()
                        ? std::to_string(resolved.requiredArguments)
                        : std::format(
                            "{}-{}",
                            resolved.requiredArguments,
                            resolved.argumentTypes.size()
                        );
                reply(
                    terminal, Level::Warning,
                    std::format(
                        "Action '{}' expects {} argument(s), received {}",
                        name,
                        expected,
                        sourceArguments->size()
                    )
                );
                return;
            }

            std::vector<Lattice::Value> arguments;
            arguments.reserve(sourceArguments->size());

            for (size_t index = 0; index < sourceArguments->size(); ++index) {
                auto value = parseValue((*sourceArguments)[index], resolved.argumentTypes[index]);
                if (!value) {
                    reply(
                        terminal, Level::Warning,
                        std::format("Invalid argument {} for action '{}'", index + 1, name)
                    );
                    return;
                }
                arguments.push_back(std::move(*value));
            }

            const Lattice::NodeId previous = terminal.current();
            Lattice::ActionContext context{previous};
            resolved.invoke(resolved.object, context, arguments);

            if (!tree_.contains(context.node()))
                throw Lattice::Exception<CommandDispatcher>(
                    "Action '{}' selected missing node #{}",
                    name,
                    context.node()
                );

            if (context.node() != previous)
                terminal.setCurrent(context.node(), tree_.path(context.node()));

            std::string output;
            for (const Lattice::ActionOutput& item : context.output()) {
                if (const auto* value = std::get_if<Lattice::Value>(&item)) {
                    output += value->toString();
                    output += '\n';
                    continue;
                }

                const auto& view = std::get<Lattice::ActionView>(item);
                output += std::format("Unsupported action view '{}'\n", view.type());
            }
            if (!output.empty())
                terminal.write(output);
            return;
        }

        if (!resolved.get) {
            reply(terminal, Level::Warning, std::format("Export '{}' is not readable", name));
            return;
        }

        const Lattice::Value current = resolved.get(resolved.object);
        if (argument.empty()) {
            // A choice without a value: pick it from a list.
            const auto rules = exports_.rules(resolved.id);
            if (!rules.choices.empty()) {
                Terminal::Menu menu{.command = std::string(selector), .name = std::string(name), .current = current.toString()};
                for (const auto& option : rules.choices) {
                    if (option.toString() == menu.current) menu.selected = menu.options.size();
                    menu.options.push_back(option.toString());
                }
                if (terminal.openMenu(menu)) return;
            }
            reply(terminal, std::format("{} = {}{}", name, current.toString(), formatRules(rules)));
            return;
        }

        const auto value = parseValue(argument, current);
        if (!value || !resolved.set) {
            reply(terminal, Level::Warning, std::format("Cannot assign '{}' to '{}'", argument, name));
            return;
        }

        if (const auto result = exports_.set(resolved, *value); !result) {
            refused(terminal, name, argument, result.rejection(), exports_.rules(resolved.id));
            return;
        }
        reply(terminal, std::format("{} = {}", name, resolved.get(resolved.object).toString()));
    } catch (const std::exception& error) {
        reply(terminal, Level::Error, std::format("Command failed: {}", error.what()));
    }
}

}
