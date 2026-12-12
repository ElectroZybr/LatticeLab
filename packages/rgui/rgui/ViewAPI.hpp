#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/StyleSheetContainer.h>
#include <lattice-tools/TextTheme.hpp>

namespace Rgui {

/// Any UI view mountable either directly inside an Rgui window (`Window/content`)
/// or inside a compositor group tab (`Rgui-dock`).
class ViewAPI {
public:
    virtual ~ViewAPI() = default;

    /// Display title (used for window title or tab label).
    virtual std::string_view title() const { return {}; }

    /// Optional RCSS stylesheet merged once into the owning document before mount().
    virtual std::filesystem::path stylesheet() const { return {}; }

    /// Mount this view's DOM and listeners into `container`.
    virtual void mount(Rml::Element& container) = 0;

    /// Detach listeners and DOM before `container` is cleared or the view is destroyed.
    virtual void unmount() = 0;

    /// Optional per-frame tick before Rml::Context::Update().
    virtual void update(float dt) { (void)dt; }
};

namespace detail {

struct Rgb8 {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

inline Rgb8 fromHex(uint32_t rgb) noexcept {
    return {static_cast<uint8_t>((rgb >> 16) & 0xFF), static_cast<uint8_t>((rgb >> 8) & 0xFF),
            static_cast<uint8_t>(rgb & 0xFF)};
}

inline Rgb8 paletteColor(const Lattice::TextTheme& theme, std::string_view name, uint32_t fallback) noexcept {
    if (const auto* style = theme.findStyle(name); style && style->color.kind == Lattice::TextColor::Kind::Rgb)
        return fromHex(style->color.value);
    return fromHex(fallback);
}

inline Rgb8 mixRgb(Rgb8 a, Rgb8 b, double t) noexcept {
    const auto lerp = [t](uint8_t x, uint8_t y) {
        return static_cast<uint8_t>(std::clamp(std::lround(x + (y - x) * t), 0l, 255l));
    };
    return {lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b)};
}

inline Rgb8 shiftRgb(Rgb8 c, int delta) noexcept {
    const auto shift = [delta](uint8_t x) { return static_cast<uint8_t>(std::clamp(int(x) + delta, 0, 255)); };
    return {shift(c.r), shift(c.g), shift(c.b)};
}

inline std::string hexStr(Rgb8 c) { return std::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b); }

inline std::string rgbaStr(Rgb8 c, double alpha) {
    return std::format("rgba({}, {}, {}, {})", c.r, c.g, c.b,
                       static_cast<int>(std::clamp(std::lround(alpha * 255.0), 0l, 255l)));
}

} // namespace detail

struct ThemeTokens {
    std::array<float, 4> clearColor{0.075f, 0.075f, 0.090f, 1.0f};
    std::array<std::pair<std::string_view, std::string>, 17> vars;
};

/// Compute the active LatticeLab UI palette tokens from `Lattice::TextTheme::system()`,
/// matching `packages/wgui/config/theme/style/standard.css`.
inline ThemeTokens currentThemeTokens() {
    const auto& theme = Lattice::TextTheme::system();
    const auto bg = detail::paletteColor(theme, "bg", 0x1b1b1f);
    const auto text = detail::paletteColor(theme, "light", 0xe6edf3);
    const auto accent = detail::paletteColor(theme, "acc", 0x42b883);
    const auto heading = detail::paletteColor(theme, "a2", 0x17a7cc);
    const auto name = detail::paletteColor(theme, "a", 0xbb9af7);
    const auto ok = detail::paletteColor(theme, "ok", 0x28d08a);
    const auto warning = detail::paletteColor(theme, "wrn", 0xffff55);
    const auto danger = detail::paletteColor(theme, "err", 0xe35d5d);

    const auto bgSecondary = detail::shiftRgb(bg, -8);
    const auto bgTertiary = detail::mixRgb(bg, text, 0.035);
    const auto bgHover = detail::mixRgb(bg, text, 0.08);
    const auto border = detail::mixRgb(bg, text, 0.09);
    const auto accentHover = detail::mixRgb(accent, {255, 255, 255}, 0.14);

    return ThemeTokens{
        .clearColor = {bgSecondary.r / 255.0f, bgSecondary.g / 255.0f, bgSecondary.b / 255.0f, 1.0f},
        .vars = {{
            {"var(--bg)", detail::hexStr(bg)},
            {"var(--bg-secondary)", detail::hexStr(bgSecondary)},
            {"var(--bg-tertiary)", detail::hexStr(bgTertiary)},
            {"var(--bg-hover)", detail::hexStr(bgHover)},
            {"var(--border)", detail::hexStr(border)},
            {"var(--text)", detail::hexStr(text)},
            {"var(--text-secondary)", detail::rgbaStr(text, 0.70)},
            {"var(--text-muted)", detail::rgbaStr(text, 0.44)},
            {"var(--accent)", detail::hexStr(accent)},
            {"var(--accent-hover)", detail::hexStr(accentHover)},
            {"var(--accent-dim)", detail::rgbaStr(accent, 0.07)},
            {"var(--accent-drop)", detail::rgbaStr(accent, 0.20)},
            {"var(--heading)", detail::hexStr(heading)},
            {"var(--name)", detail::hexStr(name)},
            {"var(--ok)", detail::hexStr(ok)},
            {"var(--warning)", detail::hexStr(warning)},
            {"var(--danger)", detail::hexStr(danger)},
        }},
    };
}

/// Fast hash of the active `TextTheme::system()` base palette for live hot-reload detection.
inline uint64_t paletteHash() noexcept {
    const auto& theme = Lattice::TextTheme::system();
    uint64_t h = 14695981039346656037ull;
    for (const std::string_view key : {"bg", "light", "acc", "a2", "a", "ok", "wrn", "err"}) {
        const auto* style = theme.findStyle(key);
        const uint32_t v = (style && style->color.kind == Lattice::TextColor::Kind::Rgb) ? style->color.value : 0u;
        h ^= v;
        h *= 1099511628211ull;
    }
    return h;
}

/// Substitute `var(--...)` palette tokens in RCSS source using the active `TextTheme::system()`.
inline std::string resolveThemeRcss(std::string_view rcss) {
    const auto tokens = currentThemeTokens();
    std::string out(rcss);
    for (const auto& [needle, value] : tokens.vars) {
        size_t pos = 0;
        while ((pos = out.find(needle, pos)) != std::string::npos) {
            out.replace(pos, needle.size(), value);
            pos += value.size();
        }
    }
    return out;
}

inline Rml::SharedPtr<Rml::StyleSheetContainer> loadThemedStyleSheet(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) return nullptr;
    std::ostringstream ss;
    ss << in.rdbuf();
    return Rml::Factory::InstanceStyleSheetString(resolveThemeRcss(ss.str()));
}

/// Merge `file` (with live `var(--...)` theme resolution) into `container`'s owning document once.
inline void attachStylesheet(Rml::Element& container, const std::filesystem::path& file) {
    if (file.empty()) return;
    Rml::ElementDocument* doc = container.GetOwnerDocument();
    if (!doc) doc = dynamic_cast<Rml::ElementDocument*>(&container);
    if (!doc) return;
    const std::string key = file.string();
    const std::string token = "|" + key + "|";
    const Rml::String loaded = doc->GetAttribute<Rml::String>("data-rgui-sheets", "");
    if (loaded.find(token) != Rml::String::npos) return;
    auto extra = loadThemedStyleSheet(file);
    if (!extra) return;
    if (const auto* existing = doc->GetStyleSheetContainer())
        doc->SetStyleSheetContainer(existing->CombineStyleSheetContainer(*extra));
    else
        doc->SetStyleSheetContainer(std::move(extra));
    doc->SetAttribute("data-rgui-sheets", loaded + token);
}

/// Re-resolve every attached stylesheet on `doc` against the current `TextTheme::system()` palette.
inline void rebuildDocumentStyles(Rml::ElementDocument& doc) {
    const Rml::String loaded = doc.GetAttribute<Rml::String>("data-rgui-sheets", "");
    Rml::SharedPtr<Rml::StyleSheetContainer> combined;
    size_t pos = 0;
    while (pos < loaded.size()) {
        const size_t open = loaded.find('|', pos);
        if (open == Rml::String::npos) break;
        const size_t close = loaded.find('|', open + 1);
        if (close == Rml::String::npos) break;
        const std::string path = loaded.substr(open + 1, close - open - 1);
        pos = close + 1;
        if (path.empty()) continue;
        if (auto sheet = loadThemedStyleSheet(path)) {
            if (combined)
                combined = combined->CombineStyleSheetContainer(*sheet);
            else
                combined = std::move(sheet);
        }
    }
    if (combined) doc.SetStyleSheetContainer(std::move(combined));
}

/// Resolve an asset file from the bundled release layout first, then the source tree fallback.
inline std::filesystem::path resolvePackageAsset(std::string_view packageDir,
                                                 const std::filesystem::path& sourceAssetsDir,
                                                 const std::filesystem::path& relative) {
    if (relative.is_absolute() && std::filesystem::exists(relative)) return relative;
    const auto bundled = std::filesystem::current_path() / "packages" / packageDir / "assets" / relative;
    if (std::filesystem::exists(bundled)) return bundled;
    return sourceAssetsDir / relative;
}

} // namespace Rgui
