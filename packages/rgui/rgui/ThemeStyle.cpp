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
using PaletteVec = std::vector<std::pair<std::string, uint32_t>>;

Rgb8 fromHex(uint32_t rgb) noexcept { return {uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb)}; }
uint8_t clampU8(double v) noexcept { return uint8_t(std::clamp(std::lround(v), 0l, 255l)); }
Rgb8 mixRgb(Rgb8 a, Rgb8 b, double t) noexcept {
    return {clampU8(a.r + (b.r - a.r) * t), clampU8(a.g + (b.g - a.g) * t), clampU8(a.b + (b.b - a.b) * t)};
}
std::string hexStr(Rgb8 c) { return std::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b); }
std::string rgbaStr(Rgb8 c, double a) { return std::format("rgba({}, {}, {}, {})", c.r, c.g, c.b, clampU8(a * 255.0)); }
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

ThemeTokens computeTokens(const PaletteVec& pal, std::string_view font, std::string_view mono, int fontSize,
                          std::string_view radius) {
    const auto bg = fromHex(findColor(pal, "bg", 0x1b1b1f)), text = fromHex(findColor(pal, "light", 0xe6edf3)),
               acc = fromHex(findColor(pal, "acc", 0x42b883));
    const bool light = (0.2126 * bg.r + 0.7152 * bg.g + 0.0722 * bg.b) / 255.0 > 0.5;
    const auto bg2 = light ? mixRgb(bg, text, 0.04) : Rgb8{clampU8(bg.r - 8), clampU8(bg.g - 8), clampU8(bg.b - 8)};
    ThemeTokens out{.clearColor = {bg2.r / 255.0f, bg2.g / 255.0f, bg2.b / 255.0f, 1.0f}};
    out.vars = {{"var(--bg)", hexStr(bg)},
                {"var(--bg-secondary)", hexStr(bg2)},
                {"var(--bg-tertiary)", hexStr(mixRgb(bg, text, light ? 0.05 : 0.035))},
                {"var(--bg-hover)", hexStr(mixRgb(bg, text, 0.08))},
                {"var(--border)", hexStr(mixRgb(bg, text, light ? 0.14 : 0.09))},
                {"var(--text)", hexStr(text)},
                {"var(--text-secondary)", rgbaStr(text, 0.70)},
                {"var(--text-muted)", rgbaStr(text, 0.44)},
                {"var(--accent)", hexStr(acc)},
                {"var(--accent-hover)", hexStr(mixRgb(acc, light ? Rgb8{} : Rgb8{255, 255, 255}, 0.14))},
                {"var(--accent-dim)", rgbaStr(acc, 0.07)},
                {"var(--accent-drop)", rgbaStr(acc, 0.20)},
                {"var(--font-ui)", font.empty() ? "sans-serif" : std::string(font)},
                {"var(--font-mono)", mono.empty() ? "monospace" : std::string(mono)},
                {"var(--font-size)", std::format("{}dp", fontSize)},
                {"var(--radius)", std::string(radius)}};
    struct Tok {
        const char *v, *k;
        uint32_t fb;
    };
    for (const Tok& t :
         {Tok{"var(--heading)", "a2", 0x17a7cc}, Tok{"var(--name)", "a", 0xbb9af7}, Tok{"var(--ok)", "ok", 0x28d08a},
          Tok{"var(--warning)", "wrn", 0xffff55}, Tok{"var(--danger)", "err", 0xe35d5d}})
        out.vars.emplace_back(t.v, hexStr(fromHex(findColor(pal, t.k, t.fb))));
    for (const auto& [k, rgb] : pal) out.vars.emplace_back(std::format("var(--palette-{})", k), hexStr(fromHex(rgb)));
    return out;
}

std::string sanitizeUnsupportedCss(std::string_view raw) {
    if (raw.find("@layer") == std::string_view::npos && raw.find("oklch(") == std::string_view::npos &&
        raw.find("color-mix(") == std::string_view::npos)
        return std::string(raw);
    std::string out, line;
    std::istringstream in{std::string(raw)};
    for (int depth = 0; std::getline(in, line);) {
        if (depth > 0 || line.find("@layer") != std::string::npos || line.find(":root") != std::string::npos) {
            for (char c : line) depth += (c == '{') - (c == '}');
        } else if (line.find("oklch(") == std::string::npos && line.find("color-mix(") == std::string::npos &&
                   line.find("contrast-color(") == std::string::npos)
            (out += line) += '\n';
    }
    return out;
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

PaletteVec readPaletteNode(const ExportsView& exports, Lattice::NodeId node) {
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
std::optional<T> getExport(const ExportsView& ex, Lattice::NodeId n, std::string_view k) {
    const auto id = n == Lattice::InvalidNodeId ? Lattice::InvalidExportId : ex.find(n, k);
    const auto v = id == Lattice::InvalidExportId ? std::nullopt : ex.value(id);
    return (v && v->is<T>()) ? std::optional{v->get<T>()} : std::nullopt;
}

} // namespace

ThemeSync::ThemeSync() : lastSystemHash_(paletteHash()) {
    std::error_code ec;
    if (const auto p = RmlSession::resolveConfig("standard.css"); std::filesystem::is_regular_file(p, ec))
        stylePath_ = p;
    tokens_ = computeTokens(systemPaletteEntries(), font_, fontMono_, fontSize_, radius_);
}
ThemeSync::~ThemeSync() { unbind(); }

void ThemeSync::bind(Lattice::TreeView tree, ExportsView exports, Lattice::NodeId root) {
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
    radius_ = (stylePath_.filename() == "compact.css") ? "3dp" : "5dp";
    tokens_ = computeTokens(pal.empty() ? systemPaletteEntries() : pal, font_, fontMono_, fontSize_, radius_);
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
    }
    treeDirty_ = paramsDirty_ = false;
    lastSystemHash_ = sysHash;
    if (themeNode_ != Lattice::InvalidNodeId) {
        readBoundTheme();
        session.ensureFontLoaded(font_);
        session.ensureFontLoaded(fontMono_);
    } else
        tokens_ = computeTokens(systemPaletteEntries(), font_, fontMono_, fontSize_, radius_);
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
    push(stylePath_);
    for (const auto& s : snippetPaths_) push(s);
    for (const auto& e : extra) push(e);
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

ThemeTokens currentThemeTokens() { return computeTokens(systemPaletteEntries(), "", "", 13, "5dp"); }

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
