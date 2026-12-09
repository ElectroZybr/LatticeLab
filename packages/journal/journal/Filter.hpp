#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <lattice-messages/Messages.hpp>

namespace Journal {

namespace detail {

inline char lowerAscii(char ch) noexcept { return static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); }

inline std::string toLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) out.push_back(lowerAscii(ch));
    return out;
}

inline bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
    return true;
}

inline bool startsWithIgnoreCase(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (lowerAscii(text[i]) != lowerAscii(prefix[i])) return false;
    return true;
}

inline std::vector<std::string_view> splitTokens(std::string_view text) {
    std::vector<std::string_view> tokens;
    size_t i = 0;
    const auto isDelim = [](char ch) noexcept {
        return ch == ',' || ch == ';' || std::isspace(static_cast<unsigned char>(ch)) != 0;
    };
    while (i < text.size()) {
        while (i < text.size() && isDelim(text[i])) ++i;
        if (i >= text.size()) break;
        const size_t start = i;
        while (i < text.size() && !isDelim(text[i])) ++i;
        tokens.push_back(text.substr(start, i - start));
    }
    return tokens;
}

inline std::optional<Lattice::MessageLevel> parseSingleLevel(std::string_view token) noexcept {
    if (equalsIgnoreCase(token, "trace")) return Lattice::MessageLevel::Trace;
    if (equalsIgnoreCase(token, "info")) return Lattice::MessageLevel::Info;
    if (equalsIgnoreCase(token, "ok")) return Lattice::MessageLevel::Ok;
    if (equalsIgnoreCase(token, "action")) return Lattice::MessageLevel::Action;
    if (equalsIgnoreCase(token, "warning") || equalsIgnoreCase(token, "warn")) return Lattice::MessageLevel::Warning;
    if (equalsIgnoreCase(token, "error") || equalsIgnoreCase(token, "err")) return Lattice::MessageLevel::Error;
    if (equalsIgnoreCase(token, "exception") || equalsIgnoreCase(token, "exc") || equalsIgnoreCase(token, "fatal"))
        return Lattice::MessageLevel::Exception;
    return std::nullopt;
}

} // namespace detail

inline constexpr std::array<std::string_view, 6> LevelPresets = {
    "none", "exception", "errors", "problems", "info", "all",
};

inline Lattice::MessageLevelMask levelMaskForInfo() noexcept {
    using Lattice::MessageLevel;
    using Lattice::messageLevelBit;
    return Lattice::MessageLevelMask::Problems | messageLevelBit(MessageLevel::Info) |
           messageLevelBit(MessageLevel::Ok) | messageLevelBit(MessageLevel::Action);
}

inline Lattice::MessageLevelMask levelMaskForErrors() noexcept {
    using Lattice::MessageLevel;
    using Lattice::messageLevelBit;
    return messageLevelBit(MessageLevel::Error) | messageLevelBit(MessageLevel::Exception);
}

inline std::optional<Lattice::MessageLevelMask> parseLevelPreset(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) text.remove_suffix(1);

    if (detail::equalsIgnoreCase(text, "none")) return Lattice::MessageLevelMask::None;
    if (detail::equalsIgnoreCase(text, "exception")) return Lattice::messageLevelBit(Lattice::MessageLevel::Exception);
    if (detail::equalsIgnoreCase(text, "errors")) return levelMaskForErrors();
    if (detail::equalsIgnoreCase(text, "problems")) return Lattice::MessageLevelMask::Problems;
    if (detail::equalsIgnoreCase(text, "info")) return levelMaskForInfo();
    if (detail::equalsIgnoreCase(text, "all")) return Lattice::MessageLevelMask::All;
    return std::nullopt;
}

inline std::string formatLevelPreset(Lattice::MessageLevelMask mask) {
    using Mask = Lattice::MessageLevelMask;
    if (mask == Mask::None) return "none";
    if (mask == Lattice::messageLevelBit(Lattice::MessageLevel::Exception)) return "exception";
    if (mask == levelMaskForErrors()) return "errors";
    if (mask == Mask::Problems) return "problems";
    if (mask == levelMaskForInfo()) return "info";
    if (mask == Mask::All) return "all";
    return "none";
}

struct SourceFilter {
    std::vector<std::string> allowed;
    std::vector<std::string> muted;

    static std::vector<std::string> parseList(std::string_view text) {
        std::vector<std::string> result;
        for (std::string_view token : detail::splitTokens(text)) {
            std::string normalized = detail::toLowerAscii(token);
            if (!normalized.empty() && std::ranges::find(result, normalized) == result.end())
                result.push_back(std::move(normalized));
        }
        return result;
    }

    static std::string formatList(const std::vector<std::string>& items) {
        std::string out;
        for (const auto& item : items) {
            if (item.empty()) continue;
            if (!out.empty()) out += ", ";
            out += item;
        }
        return out;
    }

    bool matches(std::string_view source) const noexcept {
        if (!allowed.empty() && !matchesAny(source, allowed)) return false;
        if (matchesAny(source, muted)) return false;
        return true;
    }

private:
    static bool matchesPattern(std::string_view source, std::string_view pattern) noexcept {
        if (pattern.empty()) return false;
        if (pattern.back() == '*') {
            const std::string_view prefix = pattern.substr(0, pattern.size() - 1);
            return detail::startsWithIgnoreCase(source, prefix);
        }
        return detail::equalsIgnoreCase(source, pattern);
    }

    static bool matchesAny(std::string_view source, const std::vector<std::string>& patterns) noexcept {
        return std::ranges::any_of(patterns, [&](const std::string& p) { return matchesPattern(source, p); });
    }
};

} // namespace Journal
