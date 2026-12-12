#pragma once

#include <memory>

#include "ViewAPI.hpp"

namespace Rml {
class EventListener;
}

namespace Rgui {

/// Minimal standalone ViewAPI implementation (usable directly in Rgui/Window/content or in a dock tab).
class WelcomeView final : public ViewAPI {
public:
    WelcomeView();
    ~WelcomeView() override;

    std::string_view title() const override { return "Welcome"; }
    std::filesystem::path stylesheet() const override;
    void mount(Rml::Element& container) override;
    void unmount() override;

private:
    Rml::Element* container_ = nullptr;
    Rml::Element* button_ = nullptr;
    std::unique_ptr<Rml::EventListener> listener_;
};

} // namespace Rgui
