#include "Fonts.hpp"
#include "platform/Platform.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>
#include <unordered_set>

namespace Theme {
namespace {

bool isFontExtension(const std::filesystem::path& file) {
    auto ext = file.extension().string();
    for (char& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".ttf" || ext == ".otf" || ext == ".woff2" || ext == ".woff";
}

bool lessCaseInsensitive(const std::string& a, const std::string& b) {
    return std::ranges::lexicographical_compare(
        a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
}

std::vector<std::filesystem::path> defaultFontFolders() {
    std::vector<std::filesystem::path> folders;
    std::error_code error;
    std::vector<std::filesystem::path> packageFolders;
    for (const auto& entry : std::filesystem::directory_iterator("packages", error)) {
        if (!entry.is_directory(error)) continue;
        packageFolders.push_back(entry.path() / "config" / "theme" / "fonts");
    }
    std::ranges::sort(packageFolders);
    folders.insert(folders.end(), packageFolders.begin(), packageFolders.end());
    folders.emplace_back(std::filesystem::path("config") / "theme" / "fonts");
    folders.emplace_back(std::filesystem::path("user") / "config" / "theme" / "fonts");
    return folders;
}

void sortUnique(std::vector<std::string>& values) {
    std::ranges::sort(values, lessCaseInsensitive);
    const auto [first, last] = std::ranges::unique(values);
    values.erase(first, last);
}

std::vector<std::string> buildChoices(const std::vector<std::string>& configFonts,
                                      const std::vector<std::string>& systemFamilies) {
    std::vector<std::string> out;
    out.reserve(configFonts.size() + systemFamilies.size());
    std::unordered_set<std::string> seen;
    for (const auto& name : configFonts) {
        if (!name.empty() && seen.insert(name).second) out.push_back(name);
    }
    for (const auto& name : systemFamilies) {
        if (!name.empty() && seen.insert(name).second) out.push_back(name);
    }
    return out;
}

}

Fonts::Fonts(std::vector<std::filesystem::path> folders, bool includeSystem) {
    if (folders.empty()) folders = defaultFontFolders();
    for (const auto& folder : folders) {
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
            if (error || !entry.is_regular_file(error)) continue;
            if (!isFontExtension(entry.path())) continue;
            const auto stem = entry.path().stem().string();
            if (!stem.empty()) configFonts_.push_back(stem);
        }
    }
    sortUnique(configFonts_);

    Platform::SystemFonts sys;
    if (includeSystem) {
        sys = Platform::systemFonts();
        if (!sys.defaultUi.empty()) sys.all.push_back(sys.defaultUi);
        if (!sys.defaultMono.empty()) {
            sys.mono.push_back(sys.defaultMono);
            sys.all.push_back(sys.defaultMono);
        }
        sortUnique(sys.all);
        sortUnique(sys.mono);
    }
    uiChoices_ = buildChoices(configFonts_, sys.all);
    monoChoices_ = buildChoices(configFonts_, sys.mono.empty() ? sys.all : sys.mono);

    ui = !sys.defaultUi.empty() ? sys.defaultUi : (!uiChoices_.empty() ? uiChoices_.front() : std::string{});
    mono = !sys.defaultMono.empty() ? sys.defaultMono : (!monoChoices_.empty() ? monoChoices_.front() : std::string{});
}

}
