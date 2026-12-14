#include "ValueParser.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <format>
#include <string>

namespace Console {

std::string_view trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return value;
}

std::optional<Lattice::Value> parseValue(std::string_view source, const Lattice::Value& current) {
    source = trim(source);
    // An empty string pointer takes any value (an action argument of type Value): the text says which.
    if (current.is<std::string>() && !std::get<Lattice::StringPtr>(current)) {
        for (const Lattice::Value& shape : {Lattice::Value{int64_t{0}}, Lattice::Value{0.0}, Lattice::Value{false}})
            if (auto parsed = parseValue(source, shape)) return parsed;
        return Lattice::Value{std::string(source)};
    }
    if (current.is<std::string>()) return Lattice::Value{std::string(source)};

    if (current.is<bool>()) {
        if (source == "true" || source == "on" || source == "1") return Lattice::Value{true};
        if (source == "false" || source == "off" || source == "0") return Lattice::Value{false};
        return std::nullopt;
    }

    if (current.is<int64_t>()) {
        int64_t value = 0;
        const auto [end, error] = std::from_chars(source.data(), source.data() + source.size(), value);
        if (error == std::errc{} && end == source.data() + source.size()) return Lattice::Value{value};
        return std::nullopt;
    }

    if (current.is<double>()) {
        std::string owned(source);
        char* end = nullptr;
        const double value = std::strtod(owned.c_str(), &end);
        if (end == owned.c_str() + owned.size()) return Lattice::Value{value};
    }
    return std::nullopt;
}

std::optional<std::vector<std::string>> parseArguments(std::string_view source) {
    std::vector<std::string> result;
    size_t position = 0;

    while (position < source.size()) {
        while (position < source.size() && std::isspace(static_cast<unsigned char>(source[position]))) ++position;
        if (position == source.size()) break;

        std::string argument;
        char quote = 0;

        while (position < source.size()) {
            const char value = source[position++];

            if (quote != 0) {
                if (value == quote) {
                    quote = 0;
                } else if (value == '\\' && position < source.size()) {
                    argument += source[position++];
                } else {
                    argument += value;
                }
                continue;
            }

            if (value == '\'' || value == '"') {
                quote = value;
            } else if (value == '\\' && position < source.size()) {
                argument += source[position++];
            } else if (std::isspace(static_cast<unsigned char>(value))) {
                break;
            } else {
                argument += value;
            }
        }

        if (quote != 0) return std::nullopt;

        result.push_back(std::move(argument));
    }

    return result;
}

namespace {
// Calls `at(position)` for each character outside quotes and escapes; it returns how many
// following characters it consumed.
template<class At>
void scanUnquoted(std::string_view line, At&& at) {
    char quote = 0;
    for (size_t position = 0; position < line.size(); ++position) {
        const char value = line[position];
        if (value == '\\')
            ++position;
        else if (quote != 0) {
            if (value == quote) quote = 0;
        } else if (value == '\'' || value == '"')
            quote = value;
        else
            position += at(position);
    }
}
}

std::vector<ChainLink> splitChain(std::string_view line) {
    std::vector<ChainLink> result;
    ChainLink link;
    size_t begin = 0;
    scanUnquoted(line, [&](size_t position) -> size_t {
        const bool chained = line.substr(position).starts_with("&&");
        if (line[position] != ';' && !chained) return 0;
        link.command = trim(line.substr(begin, position - begin));
        result.push_back(link);
        link.afterSuccess = chained;
        begin = position + (chained ? 2 : 1);
        return chained ? 1 : 0;
    });
    link.command = trim(line.substr(std::min(begin, line.size())));
    result.push_back(link);
    return result;
}

Pipeline splitPipeline(std::string_view command) {
    Pipeline result;
    std::vector<std::string_view> parts;
    size_t begin = 0;
    scanUnquoted(command, [&](size_t position) -> size_t {
        if (command[position] != '|') return 0;
        parts.push_back(trim(command.substr(begin, position - begin)));
        begin = position + 1;
        return 0;
    });
    parts.push_back(trim(command.substr(begin)));
    result.command = parts.front();
    result.filters.assign(parts.begin() + 1, parts.end());
    return result;
}

bool containsText(std::string_view text, std::string_view needle) {
    const auto lower = [](char value) { return std::tolower(static_cast<unsigned char>(value)); };
    return !std::ranges::search(text, needle, {}, lower, lower).empty() || needle.empty();
}

bool startsWithText(std::string_view text, std::string_view prefix) {
    if (prefix.size() > text.size()) return false;
    const auto lower = [](char value) { return std::tolower(static_cast<unsigned char>(value)); };
    return std::ranges::equal(text.substr(0, prefix.size()), prefix, {}, lower, lower);
}

std::string argumentUsage(std::span<const std::string> names, size_t required) {
    std::string usage;
    for (size_t index = 0; index < names.size(); ++index)
        usage += std::format("{}<{}{}>", index == 0 ? "" : " ", index < required ? "" : "?", names[index]);
    return usage;
}

Lattice::NodeId resolveTreePath(const Lattice::TreeView& tree, Lattice::NodeId current, std::string_view expression) {
    if (!tree.contains(current)) return Lattice::InvalidNodeId;

    const Lattice::NodeId root = tree.root(current);
    if (expression.empty()) return current;

    if (expression.front() == '/') {
        current = root;
        expression.remove_prefix(1);
    }

    size_t begin = 0;
    bool first = true;

    while (begin <= expression.size()) {
        size_t end = expression.find('/', begin);
        if (end == std::string_view::npos) end = expression.size();

        const std::string_view segment = expression.substr(begin, end - begin);
        if (!segment.empty() && segment != ".") {
            if (segment.front() == '#') {
                Lattice::NodeId id = Lattice::InvalidNodeId;
                const char* end = segment.data() + segment.size();
                const auto [position, error] = std::from_chars(segment.data() + 1, end, id);
                if (error != std::errc{} || position != end || !tree.contains(id)) return Lattice::InvalidNodeId;
                current = id;
            } else if (segment == "..") {
                const Lattice::NodeId parent = tree.parent(current);
                if (parent != Lattice::InvalidNodeId) current = parent;
            } else if (first && segment == tree.label(root)) {
                current = root;
            } else {
                Lattice::NodeId found = Lattice::InvalidNodeId;
                const auto children = tree.children(current);
                for (Lattice::NodeId child : children) {
                    if (tree.label(child) != segment) continue;
                    if (found != Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
                    found = child;
                }
                if (found == Lattice::InvalidNodeId) {
                    for (Lattice::NodeId child : children) {
                        if (tree.info(child).name != segment) continue;
                        if (found != Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
                        found = child;
                    }
                }
                if (found == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
                current = found;
            }
        }

        first = false;
        if (end == expression.size()) break;
        begin = end + 1;
    }

    return current;
}

}
