#pragma once

#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace Theme::Platform {
namespace detail {

inline std::string_view trim(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

inline std::string_view primaryFamily(std::string_view familyList) {
    const auto trimmed = trim(familyList);
    const auto comma = trimmed.find(',');
    return trim(comma == std::string_view::npos ? trimmed : trimmed.substr(0, comma));
}

inline bool isFontFile(const std::filesystem::path& file) {
    auto ext = file.extension().string();
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".ttf" || ext == ".otf" || ext == ".woff2" || ext == ".woff";
}

inline std::string queryDefaultFont(const char* pattern) {
    std::string result;
    const std::string command = std::string("fc-match --format='%{family}\\n' ") + pattern + " 2>/dev/null";
    if (FILE* pipe = ::popen(command.c_str(), "r")) {
        std::array<char, 512> line{};
        if (std::fgets(line.data(), static_cast<int>(line.size()), pipe))
            result = std::string(primaryFamily(line.data()));
        ::pclose(pipe);
    }
    return result;
}

inline void scanDirectoryFallback(SystemFonts& result) {
    std::vector<std::filesystem::path> roots{"/usr/share/fonts", "/usr/local/share/fonts"};
    if (const char* home = std::getenv("HOME"); home && *home) {
        const std::filesystem::path homeDir{home};
        roots.push_back(homeDir / ".local" / "share" / "fonts");
        roots.push_back(homeDir / ".fonts");
    }
    for (const auto& root : roots) {
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator it{root, error}, end; it != end; it.increment(error)) {
            if (error || !it->is_regular_file(error)) continue;
            if (isFontFile(it->path())) result.all.push_back(it->path().stem().string());
        }
    }
}

}

inline SystemFonts systemFonts() {
    SystemFonts result;
    if (FILE* pipe = ::popen("fc-list --format='%{family}\\t%{spacing}\\n' 2>/dev/null", "r")) {
        std::array<char, 4096> chunk{};
        std::string buffer;
        const auto consumeLine = [&](std::string_view line) {
            const auto tab = line.find('\t');
            const auto family = detail::primaryFamily(tab == std::string_view::npos ? line : line.substr(0, tab));
            if (family.empty()) return;
            result.all.emplace_back(family);
            if (tab != std::string_view::npos) {
                const auto spacingText = detail::trim(line.substr(tab + 1));
                if (!spacingText.empty() && std::atoi(std::string(spacingText).c_str()) >= 90)
                    result.mono.emplace_back(family);
            }
        };
        while (std::fgets(chunk.data(), static_cast<int>(chunk.size()), pipe)) {
            buffer += chunk.data();
            size_t pos = 0;
            while (const auto nl = buffer.find('\n', pos)) {
                if (nl == std::string::npos) break;
                consumeLine(std::string_view(buffer).substr(pos, nl - pos));
                pos = nl + 1;
            }
            if (pos > 0) buffer.erase(0, pos);
        }
        if (!buffer.empty()) consumeLine(buffer);
        ::pclose(pipe);
    }
    if (result.all.empty()) detail::scanDirectoryFallback(result);
    result.defaultUi = detail::queryDefaultFont("sans-serif");
    result.defaultMono = detail::queryDefaultFont("monospace");
    return result;
}

}
