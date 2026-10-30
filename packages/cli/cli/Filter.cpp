#include "Filter.hpp"

#include <charconv>
#include <format>
#include <vector>

#include "ValueParser.hpp"

namespace Console {
namespace {

std::vector<std::string_view> lines(std::string_view text) {
    std::vector<std::string_view> result;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        result.push_back(text.substr(0, end == std::string_view::npos ? text.size() : end + 1));
        text.remove_prefix(result.back().size());
    }
    return result;
}

// Text as seen on screen: CSI sequences (`ESC [ ... final`) removed.
std::string plain(std::string_view line) {
    std::string result;
    for (size_t position = 0; position < line.size(); ++position) {
        if (line[position] != '\033' || position + 1 >= line.size() || line[position + 1] != '[') {
            result += line[position];
            continue;
        }
        position += 2;
        while (position < line.size() && (line[position] < 0x40 || line[position] > 0x7e)) ++position;
    }
    return result;
}

std::expected<size_t, std::string> count(const std::vector<std::string>& arguments, std::string_view name) {
    if (arguments.size() == 1) return 10;
    size_t value = 0;
    const auto& text = arguments[1];
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (arguments.size() > 2 || error != std::errc{} || end != text.data() + text.size())
        return std::unexpected(std::format("{} expects a line count", name));
    return value;
}

}

std::expected<std::string, std::string> applyFilter(std::string_view filter, std::string_view output) {
    const auto arguments = parseArguments(filter);
    if (!arguments || arguments->empty()) return std::unexpected("Empty filter after '|'");
    const std::string& name = arguments->front();
    const auto all = lines(output);
    std::string result;

    if (name == "grep") {
        const bool invert = arguments->size() > 1 && (*arguments)[1] == "-v";
        std::string pattern;
        for (size_t index = invert ? 2 : 1; index < arguments->size(); ++index)
            pattern += (pattern.empty() ? "" : " ") + (*arguments)[index];
        if (pattern.empty()) return std::unexpected("grep expects a pattern");
        for (const auto line : all)
            if (containsText(plain(line), pattern) != invert) result += line;
        return result;
    }
    if (name == "head" || name == "tail") {
        const auto limit = count(*arguments, name);
        if (!limit) return std::unexpected(limit.error());
        const size_t kept = std::min(*limit, all.size());
        const size_t first = name == "head" ? 0 : all.size() - kept;
        for (size_t index = first; index < first + kept; ++index) result += all[index];
        return result;
    }
    if (name == "count") {
        if (arguments->size() != 1) return std::unexpected("count takes no arguments");
        return std::format("{}\n", all.size());
    }
    return std::unexpected(std::format("Unknown filter '{}': grep, head, tail, count", name));
}

}
