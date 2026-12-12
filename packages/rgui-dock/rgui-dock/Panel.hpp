#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include <rgui/ViewAPI.hpp>

namespace RguiDock {

/// One tab inside a dock Group, hosting a ViewAPI in its `view` slot.
struct Panel {
    std::string name;
    std::string title;
    Rgui::ViewAPI* view = nullptr;
    Lattice::NodeId id = Lattice::InvalidNodeId, home = Lattice::InvalidNodeId;
    uint64_t generation = 0, homeGeneration = 0;

    std::string_view label() const noexcept {
        if (!title.empty()) return title;
        if (view && !view->title().empty()) return view->title();
        return name;
    }
};

/// Minimal built-in ViewAPI for empty or placeholder panels.
class PlaceholderView final : public Rgui::ViewAPI {
public:
    explicit PlaceholderView(std::string label) : label_(std::move(label)) {}
    ~PlaceholderView() override { unmount(); }

    std::string_view title() const override { return label_; }

    void mount(Rml::Element& container, Rgui::PanelHost&) override {
        container_ = &container;
        container_->SetInnerRML("<div class=\"dock-placeholder\"><div class=\"dock-placeholder-title\">" +
                                (label_.empty() ? std::string("Panel") : label_) +
                                "</div><div class=\"dock-placeholder-sub\">No view attached</div></div>");
    }

    void unmount() override {
        if (auto* container = std::exchange(container_, nullptr)) container->SetInnerRML("");
    }

private:
    std::string label_;
    Rml::Element* container_ = nullptr;
};

} // namespace RguiDock
