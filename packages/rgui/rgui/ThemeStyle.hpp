#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <RmlUi/Core/StyleSheetContainer.h>

namespace Rml {
class Element;
class ElementDocument;
}

namespace Rgui {

class RmlSession;

struct ThemeTokens {
    std::array<float, 4> clearColor{0.075f, 0.075f, 0.090f, 1.0f};
    std::vector<std::pair<std::string, std::string>> vars;
};

class ThemeSync final {
public:
    ThemeSync();
    ~ThemeSync();
    ThemeSync(const ThemeSync&) = delete;
    ThemeSync& operator=(const ThemeSync&) = delete;

    void bind(Lattice::TreeView tree, Lattice::ExportsView exports, Lattice::NodeId root);
    void unbind();
    bool sync(RmlSession& session);
    void reload();

    uint64_t revision() const noexcept { return revision_; }
    float scaleFactor() const noexcept { return static_cast<float>(scale_) / 100.0f; }
    int fontSize() const noexcept { return fontSize_; }
    const ThemeTokens& tokens() const noexcept { return tokens_; }
    size_t cssDiskReads() const noexcept { return cssDiskReads_; }

    std::vector<std::filesystem::path> buildSheetList(std::span<const std::filesystem::path> extra) const;
    Rml::SharedPtr<Rml::StyleSheetContainer> sharedStylesheet(std::span<const std::filesystem::path> sheets);
    std::string_view readCssCached(const std::filesystem::path& file);

private:
    void readBoundTheme();

    Lattice::TreeView tree_;
    Lattice::ExportsView exports_;
    Lattice::NodeId root_{Lattice::InvalidNodeId}, themeNode_{Lattice::InvalidNodeId},
        paletteNode_{Lattice::InvalidNodeId}, styleNode_{Lattice::InvalidNodeId}, snippetsNode_{Lattice::InvalidNodeId};
    uint64_t buildObserver_ = 0, paramObserver_ = 0;
    std::unordered_set<Lattice::ExportId> watchedExports_;
    bool treeDirty_ = false, paramsDirty_ = false;
    uint64_t revision_ = 1, lastSystemHash_ = 0;
    std::string font_, fontMono_;
    int fontSize_ = 13, scale_ = 100;
    std::filesystem::path stylePath_;
    std::vector<std::filesystem::path> snippetPaths_;
    ThemeTokens tokens_;
    size_t cssDiskReads_ = 0;
    std::unordered_map<std::string, std::string> cssCache_;
    std::unordered_map<std::string, Rml::SharedPtr<Rml::StyleSheetContainer>> compiledCache_;
};

ThemeTokens currentThemeTokens();
uint64_t paletteHash() noexcept;
std::string resolveThemeRcss(std::string_view rcss);
void attachStylesheet(Rml::Element& container, const std::filesystem::path& file);
void rebuildDocumentStyles(Rml::ElementDocument& doc);

} // namespace Rgui
