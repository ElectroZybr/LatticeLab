#include "RmlRuntime.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <vector>

#include <RmlUi/Core.h>
#include <lattice-tools/Exception.hpp>

#include "SystemInterface.hpp"
#include "ViewAPI.hpp"

namespace Rgui {
namespace {

std::mutex sessionMutex;
int sessionRefs = 0;
SystemInterface* systemInterface = nullptr;
std::unordered_map<std::string, std::filesystem::path> configFonts;
std::unordered_map<std::string, bool> loadedFamilies;

std::string toLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

bool isFontExt(const std::filesystem::path& file) {
    const auto ext = toLowerAscii(file.extension().string());
    return ext == ".ttf" || ext == ".otf" || ext == ".ttc";
}

bool loadFace(const std::filesystem::path& path, const std::string& family, Rml::Style::FontWeight w, bool fb) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) &&
           Rml::LoadFontFace(path.string(), family, Rml::Style::FontStyle::Normal, w, fb);
}

#if !defined(_WIN32) && !defined(__APPLE__)
std::optional<std::filesystem::path> queryFcMatch(std::string_view pat) {
    std::string safe;
    for (unsigned char c : pat)
        if (std::isalnum(c) || c == ' ' || c == '-' || c == '_' || c == ':' || c == '=') safe.push_back(char(c));
    FILE* pipe =
        safe.empty() ? nullptr : ::popen(("fc-match --format='%{file}\\n' '" + safe + "' 2>/dev/null").c_str(), "r");
    if (!pipe) return std::nullopt;
    std::array<char, 1024> line{};
    std::string out = std::fgets(line.data(), int(line.size()), pipe) ? line.data() : "";
    ::pclose(pipe);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    std::error_code ec;
    return (!out.empty() && std::filesystem::is_regular_file(out, ec)) ? std::optional{std::filesystem::path(out)}
                                                                       : std::nullopt;
}
#endif

std::optional<std::filesystem::path> findPlatformFont(std::string_view family) {
#if defined(_WIN32) || defined(__APPLE__)
    const std::string key = toLowerAscii(family);
#if defined(_WIN32)
    for (const char* dir : {"C:/Windows/Fonts"}) {
#else
    for (const char* dir : {"/System/Library/Fonts", "/Library/Fonts"}) {
#endif
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; it != end; it.increment(ec))
            if (!ec && it->is_regular_file(ec) && isFontExt(it->path()) &&
                toLowerAscii(it->path().stem().string()).find(key) != std::string::npos)
                return it->path();
    }
    return std::nullopt;
#else
    return queryFcMatch(family);
#endif
}

struct FontPaths { const char *r, *m = nullptr, *b = nullptr; };
bool loadFamilySet(const char* family, bool fb, std::span<const FontPaths> sets, const char* fcPat) {
    for (const auto& [r, m, b] : sets) {
        if (!loadFace(r, family, Rml::Style::FontWeight::Normal, fb)) continue;
        if (m) loadFace(m, family, static_cast<Rml::Style::FontWeight>(500), false);
        if (b) loadFace(b, family, Rml::Style::FontWeight::Bold, false);
        return true;
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    if (const auto fc = queryFcMatch(fcPat)) return loadFace(*fc, family, Rml::Style::FontWeight::Normal, fb);
#endif
    return false;
}

} // namespace

RmlSession::RmlSession(Rml::RenderInterface* renderer) {
    std::scoped_lock lock(sessionMutex);
    if (sessionRefs == 0) {
        systemInterface = new SystemInterface();
        Rml::SetSystemInterface(systemInterface);
        if (renderer) Rml::SetRenderInterface(renderer);
        if (!Rml::Initialise()) {
            delete std::exchange(systemInterface, nullptr);
            throw Lattice::Exception<RmlSession>("failed to initialise RmlUi");
        }
        loadDefaultFonts();
        scanConfigFonts();
    } else if (renderer)
        Rml::SetRenderInterface(renderer);
    ++sessionRefs;
}

RmlSession::~RmlSession() {
    std::scoped_lock lock(sessionMutex);
    if (--sessionRefs == 0) {
        configFonts.clear();
        loadedFamilies.clear();
        Rml::Shutdown();
        Rml::SetRenderInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        delete std::exchange(systemInterface, nullptr);
    }
}

void RmlSession::setActiveWindow(WindowAPI* w) noexcept {
    if (systemInterface) systemInterface->setActiveWindow(w);
}
void RmlSession::clearActiveWindow(WindowAPI* w) noexcept {
    if (systemInterface && systemInterface->activeWindow() == w) systemInterface->setActiveWindow(nullptr);
}
std::filesystem::path RmlSession::resolveConfig(const std::filesystem::path& rel) {
    return resolvePackageConfig("rgui", "rgui", RGUI_CONFIG, rel);
}

bool RmlSession::ensureFontLoaded(std::string_view family) {
    while (!family.empty() && (family.front() == ' ' || family.front() == '"' || family.front() == '\''))
        family.remove_prefix(1);
    while (!family.empty() && (family.back() == ' ' || family.back() == '"' || family.back() == '\''))
        family.remove_suffix(1);
    if (family.empty() || family == "sans-serif" || family == "monospace") return true;
    std::scoped_lock lock(sessionMutex);
    const std::string key = toLowerAscii(family);
    if (const auto it = loadedFamilies.find(key); it != loadedFamilies.end()) return it->second;
    const auto cfg = configFonts.find(key);
    const auto path = cfg != configFonts.end() ? std::optional{cfg->second} : findPlatformFont(family);
    const bool ok = path && loadFace(*path, std::string(family), Rml::Style::FontWeight::Auto, false);
    return loadedFamilies.emplace(key, ok).first->second;
}

void RmlSession::scanConfigFonts() {
    std::vector<std::filesystem::path> dirs{"config/theme/fonts", "user/config/theme/fonts"};
    std::error_code ec;
    for (const auto& pkg : std::filesystem::directory_iterator("packages", ec))
        if (!ec && pkg.is_directory(ec)) dirs.push_back(pkg.path() / "config" / "theme" / "fonts");
    for (const auto& dir : dirs)
        for (const auto& e : std::filesystem::directory_iterator(dir, ec))
            if (!ec && e.is_regular_file(ec) && isFontExt(e.path()))
                if (const auto stem = e.path().stem().string(); !stem.empty()) {
                    configFonts[toLowerAscii(stem)] = e.path();
                    loadFace(e.path(), stem, Rml::Style::FontWeight::Auto, false);
                }
}

bool RmlSession::loadDefaultFonts() {
    static constexpr std::array sans{
#if defined(_WIN32)
        FontPaths{"C:/Windows/Fonts/segoeui.ttf", nullptr, "C:/Windows/Fonts/segoeuib.ttf"},
        FontPaths{"C:/Windows/Fonts/arial.ttf", nullptr, "C:/Windows/Fonts/arialbd.ttf"},
#elif defined(__APPLE__)
        FontPaths{"/System/Library/Fonts/Supplemental/Arial.ttf", nullptr,
                  "/System/Library/Fonts/Supplemental/Arial Bold.ttf"},
        FontPaths{"/System/Library/Fonts/Helvetica.ttc"},
#else
        FontPaths{"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Medium.ttf",
                  "/usr/share/fonts/noto/NotoSans-Bold.ttf"},
        FontPaths{"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                  "/usr/share/fonts/truetype/noto/NotoSans-Medium.ttf",
                  "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"},
        FontPaths{"/usr/share/fonts/liberation/LiberationSans-Regular.ttf", nullptr,
                  "/usr/share/fonts/liberation/LiberationSans-Bold.ttf"},
        FontPaths{"/usr/share/fonts/TTF/DejaVuSans.ttf", nullptr, "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"},
        FontPaths{"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", nullptr,
                  "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
#endif
    };
    static constexpr std::array mono{
#if defined(_WIN32)
        FontPaths{"C:/Windows/Fonts/consola.ttf"},
        FontPaths{"C:/Windows/Fonts/cour.ttf"},
#elif defined(__APPLE__)
        FontPaths{"/System/Library/Fonts/Menlo.ttc"},
        FontPaths{"/System/Library/Fonts/Supplemental/Courier New.ttf"},
#else
        FontPaths{"/usr/share/fonts/noto/NotoSansMono-Regular.ttf"},
        FontPaths{"/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf"},
        FontPaths{"/usr/share/fonts/TTF/DejaVuSansMono.ttf"},
        FontPaths{"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"},
        FontPaths{"/usr/share/fonts/liberation/LiberationMono-Regular.ttf"},
#endif
    };
    loadFamilySet("monospace", false, mono, ":lang=ru:monospace");
    return loadFamilySet("sans-serif", true, sans, ":lang=ru:sans-serif");
}

} // namespace Rgui
