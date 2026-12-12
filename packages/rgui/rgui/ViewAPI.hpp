#pragma once

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <Lattice/kernel/Consts.hpp>
#include <RmlUi/Core/Element.h>
#include <glm/vec2.hpp>

namespace Rgui {

struct ContextMenuItem {
    std::string label;
    std::string shortcut;
    std::function<void()> onSelect;
    bool disabled = false;
    bool separator = false;
};

/// Visible bounding box of empty dock regions for cropped underlay 3D rendering.
struct UnderlayRegion {
    glm::uvec2 fullSize{};
    glm::uvec2 offset{};
    glm::uvec2 size{};
    bool opaquePanels = true;
};

/// Host interface passed to mounted views for title/status updates, stylesheets, context menus and redraws.
class PanelHost {
public:
    virtual ~PanelHost() = default;
    virtual void setTitle(std::string_view title) { (void)title; }
    virtual void setStatus(std::string_view status) { (void)status; }
    virtual void attachStylesheet(const std::filesystem::path& file) { (void)file; }
    virtual void openContextMenu(glm::vec2 pos, Lattice::NodeId exportGroup) {
        (void)pos;
        (void)exportGroup;
    }
    virtual void openContextMenu(glm::vec2 pos, std::span<const ContextMenuItem> items) {
        (void)pos;
        (void)items;
    }
    virtual void requestRedraw() {}
    virtual void setPointerLock(bool locked) { (void)locked; }
};

/// Any UI view mountable directly inside an Rgui Stage (`content`) or inside a compositor tab (`Rgui-dock`).
class ViewAPI {
public:
    virtual ~ViewAPI() = default;

    virtual std::string_view title() const { return {}; }
    virtual std::string_view icon() const { return {}; }
    virtual std::filesystem::path stylesheet() const { return {}; }

    virtual void mount(Rml::Element& container, PanelHost& host) = 0;
    virtual void unmount() = 0;
    virtual void update(float dt) { (void)dt; }
    virtual bool needsRedraw() const { return false; }
};

/// Overlay view anchored over a Stage (notifications, floating popovers).
class FloatingViewAPI : public ViewAPI {
public:
    virtual std::string_view anchor() const { return "bottom-right"; }
    virtual bool visible() const = 0;
};

/// Resolve a config/style file through the standard layers: user/config -> config -> packages/<pkg>/config -> source.
inline std::filesystem::path resolvePackageConfig(std::string_view packageDir, std::string_view configSubdir,
                                                  const std::filesystem::path& sourceConfigDir,
                                                  const std::filesystem::path& relative) {
    if (relative.is_absolute() && std::filesystem::exists(relative)) return relative;
    const auto cwd = std::filesystem::current_path();
    for (const auto& candidate :
         {cwd / "user" / "config" / configSubdir / relative, cwd / "config" / configSubdir / relative,
          cwd / "packages" / packageDir / "config" / configSubdir / relative}) {
        if (std::filesystem::exists(candidate)) return candidate;
    }
    return sourceConfigDir / relative;
}

} // namespace Rgui
