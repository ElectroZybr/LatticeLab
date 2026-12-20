#include "ThemeStyle.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Factory.h>
#include <lattice-tools/TextTheme.hpp>

#include "RmlRuntime.hpp"

namespace Rgui {
namespace {

struct Rgb8 { uint8_t r = 0, g = 0, b = 0; };
struct Lab { double L = 0, a = 0, b = 0; };
using PaletteVec = std::vector<std::pair<std::string, uint32_t>>;

Rgb8 fromHex(uint32_t rgb) noexcept { return {uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb)}; }
uint8_t clampU8(double v) noexcept { return uint8_t(std::clamp(std::lround(v), 0l, 255l)); }
double srgbToLin(uint8_t u) noexcept {
    const double c = u / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
uint8_t linToSrgb(double c) noexcept {
    c = std::clamp(c, 0.0, 1.0);
    return clampU8((c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055) * 255.0);
}
Lab rgbToOklab(Rgb8 c) noexcept {
    const double r = srgbToLin(c.r), g = srgbToLin(c.g), b = srgbToLin(c.b);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
            1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}
Rgb8 oklabToRgb(Lab x) noexcept {
    const double l = x.L + 0.3963377774 * x.a + 0.2158037573 * x.b;
    const double m = x.L - 0.1055613458 * x.a - 0.0638541728 * x.b;
    const double s = x.L - 0.0894841775 * x.a - 1.2914855480 * x.b;
    const double l3 = l * l * l, m3 = m * m * m, s3 = s * s * s;
    return {linToSrgb(+4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3),
            linToSrgb(-1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3),
            linToSrgb(-0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3)};
}
Rgb8 mixOklab(Rgb8 a, Rgb8 b, double t) noexcept {
    const Lab la = rgbToOklab(a), lb = rgbToOklab(b);
    return oklabToRgb({la.L + (lb.L - la.L) * t, la.a + (lb.a - la.a) * t, la.b + (lb.b - la.b) * t});
}
Rgb8 shiftOklab(Rgb8 c, double dL, double mulC = 1.0) noexcept {
    const Lab x = rgbToOklab(c);
    return oklabToRgb({std::clamp(x.L + dL, 0.0, 1.0), x.a * mulC, x.b * mulC});
}
Rgb8 mixRgb(Rgb8 a, Rgb8 b, double t) noexcept {
    return {clampU8(a.r + (b.r - a.r) * t), clampU8(a.g + (b.g - a.g) * t), clampU8(a.b + (b.b - a.b) * t)};
}
std::string hexStr(Rgb8 c) { return std::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b); }
std::string rgbaStr(Rgb8 c, double a) { return std::format("rgba({}, {}, {}, {})", c.r, c.g, c.b, clampU8(a * 255.0)); }
std::string dp(int v) { return std::format("{}dp", v); }
uint32_t findColor(const PaletteVec& p, std::string_view k, uint32_t fb) {
    for (const auto& [name, rgb] : p)
        if (name == k) return rgb;
    return fb;
}
PaletteVec systemPaletteEntries() {
    PaletteVec out;
    for (const auto& e : Lattice::TextTheme::system().entries())
        if (e.style.color.kind == Lattice::TextColor::Kind::Rgb) out.emplace_back(e.name, e.style.color.value);
    return out;
}
bool hasSnippet(std::span<const std::filesystem::path> snips, std::string_view stem) {
    return std::ranges::any_of(snips, [&](const auto& p) { return p.stem() == stem; });
}

ThemeTokens computeTokens(const PaletteVec& pal, std::string_view font, std::string_view mono, int fontSize,
                          std::string_view style, std::span<const std::filesystem::path> snips) {
    const auto bg = fromHex(findColor(pal, "bg", 0x1b1b1f)), text = fromHex(findColor(pal, "light", 0xe6edf3)),
               acc = fromHex(findColor(pal, "acc", 0x42b883)), wrn = fromHex(findColor(pal, "wrn", 0xffff55)),
               err = fromHex(findColor(pal, "err", 0xe35d5d));
    const bool compact = style == "compact", sharp = style == "sharp", soft = style == "soft",
               contrast = style == "contrast", terminal = style == "terminal";
    const bool gaps = hasSnippet(snips, "panel-gaps"), glass = hasSnippet(snips, "glass");
    const int fs = compact ? std::min(fontSize, 12) : (contrast ? std::max(fontSize, 14) : fontSize);
    const auto bg2 = terminal ? bg : shiftOklab(bg, contrast ? -0.08 : -0.035);
    const auto bg3 = mixOklab(bg, text, (soft || terminal) ? 0.06 : 0.035);
    const auto bgHover = mixOklab(bg, text, 0.08);
    const auto border = mixOklab(bg, text, contrast ? 0.26 : (terminal ? 0.18 : (sharp ? 0.16 : (soft ? 0.05 : 0.09))));
    const auto accBorder = mixRgb(border, acc, 0.45);
    const int rad = (sharp || terminal) ? 0 : (soft ? 14 : (compact ? 6 : 10));
    const int radSm = (sharp || terminal) ? 0 : (soft ? 10 : rad / 2);
    const int titleH = compact ? 26 : std::max(28, fs + 15);
    const int tabsH = compact ? 24 : (soft ? 34 : std::max(30, fs + 17));
    const int ctrlH = compact ? 22 : std::max(26, fs + 13);
    const int fieldH = compact ? 24 : std::max(30, fs + 17);
    const int rowH = compact ? 21 : std::max(26, fs + 13);
    const Rgb8 selBg = fromHex(findColor(pal, "a2", 0x17a7cc));
    const char* selText = rgbToOklab(selBg).L > 0.58 ? "#000000" : "#ffffff";
    const std::string uiFont =
        terminal ? (mono.empty() ? "monospace" : std::string(mono)) : (font.empty() ? "sans-serif" : std::string(font));
    const std::string monoFont = mono.empty() ? "monospace" : std::string(mono);
    ThemeTokens out{.clearColor = {bg2.r / 255.0f, bg2.g / 255.0f, bg2.b / 255.0f, 1.0f}};
    out.vars = {
        {"var(--bg)", hexStr(bg)},
        {"var(--bg-secondary)", hexStr(bg2)},
        {"var(--bg-tertiary)", hexStr(bg3)},
        {"var(--bg-hover)", glass ? rgbaStr(text, 0.09) : hexStr(bgHover)},
        {"var(--border)", glass ? rgbaStr(text, 0.13) : hexStr(border)},
        {"var(--border-subtle)", rgbaStr(border, 0.60)},
        {"var(--text)", hexStr(text)},
        {"var(--text-secondary)", rgbaStr(text, contrast ? 0.88 : 0.70)},
        {"var(--text-muted)", rgbaStr(text, contrast ? 0.66 : 0.44)},
        {"var(--selection-bg)", rgbaStr(selBg, 0.88)},
        {"var(--selection-text)", selText},
        {"var(--accent)", hexStr(acc)},
        {"var(--accent-hover)", hexStr(shiftOklab(acc, 0.04, 1.06))},
        {"var(--accent-dim)", rgbaStr(acc, 0.07)},
        {"var(--accent-drop)", rgbaStr(acc, 0.20)},
        {"var(--accent-border)", hexStr(accBorder)},
        {"var(--heading)", hexStr(fromHex(findColor(pal, "a2", 0x17a7cc)))},
        {"var(--name)", hexStr(fromHex(findColor(pal, "a", 0xbb9af7)))},
        {"var(--ok)", hexStr(fromHex(findColor(pal, "ok", 0x28d08a)))},
        {"var(--warning)", hexStr(wrn)},
        {"var(--warning-dim)", rgbaStr(wrn, 0.03)},
        {"var(--danger)", hexStr(err)},
        {"var(--danger-dim)", rgbaStr(err, 0.14)},
        {"var(--danger-text)", "#ffffff"},
        {"var(--shadow-color)", "rgba(0, 0, 0, 90)"},
        {"var(--scroll-thumb)", hexStr(mixRgb(bg, text, 0.23))},
        {"var(--scroll-thumb-hover)", hexStr(mixRgb(bg, text, 0.34))},
        {"var(--tree-line)", rgbaStr(text, 0.18)},
        {"var(--surface-stage)", glass ? "transparent" : hexStr(bg2)},
        {"var(--surface-titlebar)", glass ? rgbaStr(bg2, 0.40) : hexStr(bg2)},
        {"var(--surface-group)", glass ? rgbaStr(bg, 0.90) : hexStr(bg)},
        {"var(--surface-tabs)", glass ? rgbaStr(bg2, 0.40) : hexStr(bg2)},
        {"var(--surface-tab-active)", glass ? rgbaStr(bg, 0.34) : hexStr(bg)},
        {"var(--surface-button)", glass ? rgbaStr(bg2, 0.36) : hexStr(bg3)},
        {"var(--surface-control)", glass ? rgbaStr(bg2, 0.36) : hexStr(soft ? bg3 : bg2)},
        {"var(--surface-readonly)", rgbaStr(bg2, 0.55)},
        {"var(--surface-popup)", glass ? rgbaStr(bg2, 0.64) : hexStr(bg2)},
        {"var(--surface-overlay)", rgbaStr(bg2, glass ? 0.64 : 0.80)},
        {"var(--font-ui)", uiFont},
        {"var(--font-mono)", monoFont},
        {"var(--font-size)", dp(fs)},
        {"var(--font-size-sm)", dp(std::max(10, fs - 1))},
        {"var(--font-size-xs)", dp(std::max(9, fs - 2))},
        {"var(--font-size-title)", dp(fs + 3)},
        {"var(--radius)", dp(rad)},
        {"var(--radius-sm)", dp(radSm)},
        {"var(--titlebar-height)", dp(titleH)},
        {"var(--tabs-height)", dp(tabsH)},
        {"var(--control-height)", dp(ctrlH)},
        {"var(--control-inner-height)", dp(std::max(16, ctrlH - 2))},
        {"var(--seg-height)", dp(std::max(14, ctrlH - 6))},
        {"var(--field-height)", dp(fieldH)},
        {"var(--list-row-height)", dp(rowH)},
        {"var(--panel-pad-y)", dp(compact ? 8 : 14)},
        {"var(--panel-pad-x)", dp(compact ? 10 : 16)},
        {"var(--panel-section-gap)", dp(compact ? 10 : 16)},
        {"var(--panel-control-gap)", dp(compact ? 4 : 6)},
        {"var(--panel-gap)", dp(gaps ? 4 : 0)},
        {"var(--panel-radius)", dp(gaps ? rad : 0)},
        {"var(--panel-header-radius-top)", gaps ? std::format("{}dp {}dp 0dp 0dp", rad, rad) : "0dp"},
        {"var(--panel-tab-inset)", dp(gaps ? 3 : 0)},
        {"var(--panel-tab-gap)", dp(gaps ? 2 : 0)},
        {"var(--panel-tab-radius)", dp(gaps ? std::max(0, rad - 3) : 0)},
        {"var(--sash-inset)", dp(gaps ? std::min(12, 4 + rad) : 0)},
        {"var(--panel-border-w)", dp(gaps ? 1 : 0)},
        {"var(--panel-border)", gaps ? hexStr(border) : "transparent"},
        {"var(--panel-active-border)", gaps ? hexStr(accBorder) : "transparent"},
        {"var(--panel-divider)", gaps ? "transparent" : hexStr(border)},
    };
    for (const auto& [k, rgb] : pal) out.vars.emplace_back(std::format("var(--palette-{})", k), hexStr(fromHex(rgb)));
    return out;
}

std::string sanitizeUnsupportedCss(std::string_view raw) {
    if (raw.find("@layer") != std::string_view::npos || raw.find("oklch(") != std::string_view::npos ||
        raw.find("color-mix(") != std::string_view::npos || raw.find(".area-group") != std::string_view::npos ||
        raw.find(".wgui-") != std::string_view::npos)
        return {};
    return std::string(raw);
}

std::filesystem::path resolveStylePath(const std::filesystem::path& file) {
    std::error_code ec;
    const auto n = file.filename();
    if (!file.empty() && (n == "standard.css" || n == "compact.css" || n == "base.css"))
        if (const auto p = RmlSession::resolveConfig(n); std::filesystem::is_regular_file(p, ec)) return p;
    return file;
}
std::string readSanitizedFile(const std::filesystem::path& file) {
    std::ifstream in(resolveStylePath(file));
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return sanitizeUnsupportedCss(ss.str());
}

std::string replaceTokens(std::string_view rcss, const ThemeTokens& tokens) {
    std::string out(rcss);
    for (const auto& [needle, val] : tokens.vars)
        for (size_t pos = 0; (pos = out.find(needle, pos)) != std::string::npos; pos += val.size())
            out.replace(pos, needle.size(), val);
    return out;
}

PaletteVec readPaletteNode(const Lattice::ExportsView& exports, Lattice::NodeId node) {
    PaletteVec palette;
    if (node == Lattice::InvalidNodeId) return palette;
    for (const auto id : exports.owned(node))
        if (const auto val = exports.value(id); val && val->is<std::string>()) try {
                if (const auto st = Lattice::parseTextStyle(val->get<std::string>());
                    st.color.kind == Lattice::TextColor::Kind::Rgb)
                    palette.emplace_back(std::string(exports.name(id)), st.color.value);
            } catch (...) {}
    return palette;
}

Rml::SharedPtr<Rml::StyleSheetContainer> appendSheet(Rml::SharedPtr<Rml::StyleSheetContainer> base,
                                                     std::string_view raw, const ThemeTokens& tokens) {
    if (raw.empty()) return base;
    auto s = Rml::Factory::InstanceStyleSheetString(replaceTokens(raw, tokens));
    if (!s) return base;
    return base ? base->CombineStyleSheetContainer(*s) : std::move(s);
}

template<typename T>
std::optional<T> getExport(const Lattice::ExportsView& ex, Lattice::NodeId n, std::string_view k) {
    const auto id = n == Lattice::InvalidNodeId ? Lattice::InvalidExportId : ex.find(n, k);
    const auto v = id == Lattice::InvalidExportId ? std::nullopt : ex.value(id);
    return (v && v->is<T>()) ? std::optional{v->get<T>()} : std::nullopt;
}

} // namespace

ThemeSync::ThemeSync() : lastSystemHash_(paletteHash()) {
    std::error_code ec;
    if (const auto p = RmlSession::resolveConfig("standard.css"); std::filesystem::is_regular_file(p, ec))
        stylePath_ = p;
    tokens_ =
        computeTokens(systemPaletteEntries(), font_, fontMono_, fontSize_, stylePath_.stem().string(), snippetPaths_);
}
ThemeSync::~ThemeSync() { unbind(); }

void ThemeSync::bind(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root) {
    unbind();
    tree_ = tree;
    exports_ = exports;
    root_ = root;
    if (!tree_ || !exports_ || root_ == Lattice::InvalidNodeId) return;
    buildObserver_ = tree_.observeBuilds([this] { treeDirty_ = true; });
    paramObserver_ = exports_.observeParameters([this](Lattice::ExportId id, Lattice::ParamChange) {
        if (watchedExports_.contains(id)) paramsDirty_ = true;
    });
    treeDirty_ = paramsDirty_ = true;
}

void ThemeSync::unbind() {
    if (paramObserver_ && exports_) exports_.unobserveParameters(paramObserver_);
    if (buildObserver_ && tree_) tree_.unobserveBuilds(buildObserver_);
    paramObserver_ = buildObserver_ = 0;
    watchedExports_.clear();
    themeNode_ = paletteNode_ = styleNode_ = snippetsNode_ = Lattice::InvalidNodeId;
}

void ThemeSync::readBoundTheme() {
    if (const auto v = getExport<std::string>(exports_, themeNode_, "font")) font_ = *v;
    if (const auto v = getExport<std::string>(exports_, themeNode_, "font_mono")) fontMono_ = *v;
    if (const auto v = getExport<int64_t>(exports_, themeNode_, "font_size")) fontSize_ = std::clamp(int(*v), 8, 36);
    if (const auto v = getExport<int64_t>(exports_, themeNode_, "scale")) scale_ = std::clamp(int(*v), 50, 250);
    if (const auto v = getExport<std::string>(exports_, styleNode_, "path"))
        stylePath_ = v->empty() ? std::filesystem::path{} : resolveStylePath(*v);
    snippetPaths_.clear();
    if (const auto v = getExport<Lattice::Array>(exports_, snippetsNode_, "paths"))
        for (const auto& item : *v)
            if (item.is<std::string>()) snippetPaths_.emplace_back(item.get<std::string>());
    const auto pal = readPaletteNode(exports_, paletteNode_);
    tokens_ = computeTokens(pal.empty() ? systemPaletteEntries() : pal, font_, fontMono_, fontSize_,
                            stylePath_.stem().string(), snippetPaths_);
}

bool ThemeSync::sync(RmlSession& session) {
    const uint64_t sysHash = paletteHash();
    if (!treeDirty_ && !paramsDirty_ && sysHash == lastSystemHash_) return false;
    if (treeDirty_) {
        watchedExports_.clear();
        themeNode_ = paletteNode_ = styleNode_ = snippetsNode_ = Lattice::InvalidNodeId;
        if (tree_ && root_ != Lattice::InvalidNodeId)
            for (const auto c : tree_.children(root_))
                if (const auto i = tree_.info(c); i.name == "Theme" || i.type == "Theme") {
                    themeNode_ = c;
                    break;
                }
        if (themeNode_ != Lattice::InvalidNodeId) {
            for (const auto c : tree_.children(themeNode_)) {
                const auto n = tree_.name(c);
                if (n == "palette")
                    paletteNode_ = c;
                else if (n == "style")
                    styleNode_ = c;
                else if (n == "snippets")
                    snippetsNode_ = c;
            }
            for (const auto node : {themeNode_, paletteNode_, styleNode_, snippetsNode_})
                if (node != Lattice::InvalidNodeId)
                    for (const auto id : exports_.owned(node)) watchedExports_.insert(id);
        }
    } else if (snippetsNode_ != Lattice::InvalidNodeId) {
        for (const auto id : exports_.owned(snippetsNode_)) watchedExports_.insert(id);
    }
    treeDirty_ = paramsDirty_ = false;
    lastSystemHash_ = sysHash;
    if (themeNode_ != Lattice::InvalidNodeId) {
        readBoundTheme();
        session.ensureFontLoaded(font_);
        session.ensureFontLoaded(fontMono_);
    } else
        tokens_ = computeTokens(systemPaletteEntries(), font_, fontMono_, fontSize_, stylePath_.stem().string(),
                                snippetPaths_);
    compiledCache_.clear();
    ++revision_;
    return true;
}

void ThemeSync::reload() {
    cssCache_.clear();
    compiledCache_.clear();
    ++revision_;
}

std::string_view ThemeSync::readCssCached(const std::filesystem::path& file) {
    const std::string key = resolveStylePath(file).generic_string();
    if (key.empty()) return {};
    if (const auto it = cssCache_.find(key); it != cssCache_.end()) return it->second;
    std::string text = readSanitizedFile(key);
    if (text.empty()) return {};
    ++cssDiskReads_;
    return cssCache_.emplace(key, std::move(text)).first->second;
}

std::vector<std::filesystem::path> ThemeSync::buildSheetList(std::span<const std::filesystem::path> extra) const {
    std::vector<std::filesystem::path> list;
    std::unordered_set<std::string> seen;
    auto push = [&](const std::filesystem::path& p) {
        if (const auto r = resolveStylePath(p); !r.empty() && seen.insert(r.generic_string()).second) list.push_back(r);
    };
    push(RmlSession::resolveConfig("base.css"));
    for (const auto& e : extra) push(e);
    push(stylePath_);
    for (const auto& s : snippetPaths_) push(s);
    return list;
}

Rml::SharedPtr<Rml::StyleSheetContainer> ThemeSync::sharedStylesheet(std::span<const std::filesystem::path> sheets) {
    std::string key;
    for (const auto& p : sheets) (key += '|') += resolveStylePath(p).generic_string();
    if (const auto it = compiledCache_.find(key); it != compiledCache_.end()) return it->second;
    Rml::SharedPtr<Rml::StyleSheetContainer> combined;
    for (const auto& p : sheets) combined = appendSheet(std::move(combined), readCssCached(p), tokens_);
    return combined ? compiledCache_.emplace(std::move(key), std::move(combined)).first->second : nullptr;
}

ThemeTokens currentThemeTokens() { return computeTokens(systemPaletteEntries(), "", "", 13, "standard", {}); }

uint64_t paletteHash() noexcept {
    const auto& theme = Lattice::TextTheme::system();
    uint64_t h = 14695981039346656037ull;
    for (const std::string_view key : {"bg", "light", "acc", "a2", "a", "ok", "wrn", "err"}) {
        const auto* st = theme.findStyle(key);
        h = (h ^ ((st && st->color.kind == Lattice::TextColor::Kind::Rgb) ? st->color.value : 0u)) * 1099511628211ull;
    }
    return h;
}

std::string resolveThemeRcss(std::string_view rcss) { return replaceTokens(rcss, currentThemeTokens()); }

void attachStylesheet(Rml::Element& container, const std::filesystem::path& file) {
    auto* doc =
        container.GetOwnerDocument() ? container.GetOwnerDocument() : dynamic_cast<Rml::ElementDocument*>(&container);
    const std::string tok = "|" + file.string() + "|";
    const Rml::String loaded = doc && !file.empty() ? doc->GetAttribute<Rml::String>("data-rgui-sheets", "") : "";
    auto extra = (!doc || file.empty() || loaded.find(tok) != Rml::String::npos)
                     ? nullptr
                     : appendSheet(nullptr, readSanitizedFile(file), currentThemeTokens());
    if (!extra) return;
    const auto* cur = doc->GetStyleSheetContainer();
    doc->SetStyleSheetContainer(cur ? cur->CombineStyleSheetContainer(*extra) : std::move(extra));
    doc->SetAttribute("data-rgui-sheets", loaded + tok);
}

void rebuildDocumentStyles(Rml::ElementDocument& doc) {
    const Rml::String loaded = doc.GetAttribute<Rml::String>("data-rgui-sheets", "");
    const auto tok = currentThemeTokens();
    Rml::SharedPtr<Rml::StyleSheetContainer> combined;
    for (size_t pos = 0, o = 0, c = 0;
         (o = loaded.find('|', pos)) != Rml::String::npos && (c = loaded.find('|', o + 1)) != Rml::String::npos;
         pos = c + 1)
        combined = appendSheet(std::move(combined), readSanitizedFile(loaded.substr(o + 1, c - o - 1)), tok);
    if (combined) doc.SetStyleSheetContainer(std::move(combined));
}

} // namespace Rgui
