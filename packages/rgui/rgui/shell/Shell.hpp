#pragma once
#include <memory>
#include <optional>
#include <unordered_map>
#include <RmlUi/Core/EventListener.h>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <lattice-tools/Document.hpp>
#include <lattice-tools/Param.hpp>
#include <rgui/ViewAPI.hpp>

namespace Rgui {
struct ExportGroup {};
struct ConfigRoot {
    std::filesystem::path folder;
    std::string package;
};
struct IconEntry {
    bool color = false;
    std::filesystem::path file;
    std::string svg;
};
std::vector<ConfigRoot> layeredConfigRoots(std::string_view sub);
using ListenerBag = std::vector<std::unique_ptr<Rml::EventListener>>;
Rml::Element* ensureOverlay(Rml::ElementDocument& doc);
glm::vec2 clampToViewport(Rml::Element& el, float x, float y, float m = 6.f);
class IconCatalog final {
public:
    explicit IconCatalog(std::vector<std::filesystem::path> r = {}) : roots_(std::move(r)) { reload(); }
    uint64_t revision() const noexcept { return rev_; }
    void reload();
    std::optional<IconEntry> find(std::string_view n) const;
    std::string sourceFor(std::string_view n) const;

private:
    std::vector<std::filesystem::path> roots_;
    std::unordered_map<std::string, IconEntry> icons_;
    uint64_t rev_ = 0;
};
class LocaleCatalog final {
public:
    LocaleCatalog(Lattice::DocumentIO* io = nullptr, std::string fb = "en", std::vector<ConfigRoot> r = {});
    const std::string& current() const noexcept { return cur_; }
    uint64_t revision() const noexcept { return rev_; }
    std::vector<std::string> choices() const;
    Lattice::ParamResult select(std::string_view c);
    void reload();
    std::string tr(std::string_view key, std::string_view fb = {}) const;

private:
    Lattice::DocumentIO* io_ = nullptr;
    std::string fb_, cur_;
    std::vector<ConfigRoot> roots_;
    std::unordered_map<std::string, std::pair<std::string, std::unordered_map<std::string, std::string>>> locs_;
    uint64_t rev_ = 0;
};
class FloatingPanel final {
public:
    ~FloatingPanel() { close(); }
    void open(Rml::ElementDocument& doc, std::string key, std::string title, std::string_view anchor = "bottom-right",
              FloatingViewAPI* view = nullptr, PanelHost* host = nullptr, Rml::Element* anchorEl = nullptr);
    void update(float dt);
    void resetPosition() { mem_.erase(key_), place(); }
    void close();
    bool isOpen() const noexcept { return bool(root_); }
    Rml::Element* element() const noexcept { return root_.get(); }
    void setOnDismiss(std::function<void()> cb) { onDismiss_ = std::move(cb); }

private:
    void handle(Rml::Event& e);
    void place();
    void dismiss() {
        auto cb = onDismiss_;
        close();
        if (cb) cb();
    }
    Rml::ObserverPtr<Rml::Element> root_, anchorEl_;
    Rml::Element* hdr_{};
    FloatingViewAPI* view_{};
    std::string key_, anchor_ = "bottom-right";
    bool drag_ = false;
    glm::vec2 off_{};
    std::unordered_map<std::string, glm::vec2> mem_;
    std::function<void()> onDismiss_;
    ListenerBag ls_;
};
struct ShellServices {
    Lattice::ExportsView exports;
    Lattice::TreeView tree;
    const LocaleCatalog* locales{};
    const IconCatalog* icons{};
    std::function<ViewAPI*(Lattice::NodeId)> resolveView;
};
class MenuRenderer final {
public:
    MenuRenderer(ShellServices sv, PanelHost& host) : sv_(std::move(sv)), host_(host) {}
    ~MenuRenderer() { unmount(); }
    void mountBar(Rml::Element& container, Lattice::NodeId rootGroup);
    void openPopup(Rml::Element& a, Lattice::NodeId g, int d = 0);
    void openContextMenu(Rml::ElementDocument& doc, glm::vec2 pos, Lattice::NodeId group);
    void openContextMenu(Rml::ElementDocument& doc, glm::vec2 pos, std::span<const ContextMenuItem> items);
    void closePopups(int fromDepth = 0);
    bool sync(bool windowMaximized = false);
    bool isOpen() const noexcept { return !popups_.empty(); }
    void unmount();

private:
    struct Popup {
        Rml::ObserverPtr<Rml::Element> el;
        int dp = 0;
        int act = -1;
        Rml::Element* activeSub = nullptr;
        std::vector<Rml::Element*> rows;
        std::vector<std::function<void()>> onAct, onSub;
        ListenerBag ls;
    };
    struct BarItem {
        Rml::ObserverPtr<Rml::Element> row, icon;
        Lattice::ExportId countId = Lattice::InvalidExportId;
        bool isMaximize = false;
    };
    Rml::Element* addItem(Popup& p, Rml::ElementDocument& d, std::string_view l, std::string_view ic,
                          std::string_view r, std::function<void()> a, std::function<void()> sb = {}, bool dis = false);
    void popBar(Rml::Element& dst, Lattice::NodeId g);
    void openGrp(Rml::ElementDocument& d, float x, float y, Lattice::NodeId g, int dp);
    void addExp(Popup& p, Rml::ElementDocument& d, Lattice::NodeId sc, Lattice::ExportId id, int dp);
    void addParam(Popup& p, Rml::ElementDocument& d, Lattice::ExportId id, std::string_view nm, int dp);
    void show(Rml::ElementDocument& d, Popup p, float x, float y, int dp);
    void key(int k);
    std::string shortcut(Lattice::NodeId sc, Lattice::ExportId id) const;
    ShellServices sv_;
    PanelHost& host_;
    Rml::ObserverPtr<Rml::Element> bar_, openTrig_;
    std::vector<std::pair<Rml::ObserverPtr<Rml::Element>, Lattice::NodeId>> barTriggers_;
    std::vector<BarItem> barItems_;
    std::optional<bool> lastMaximized_;
    bool openByHover_ = false;
    std::vector<Popup> popups_;
    std::vector<ViewAPI*> barV_;
    std::vector<std::pair<int, ViewAPI*>> popV_;
    ListenerBag barLs_, docLs_;
};
} // namespace Rgui