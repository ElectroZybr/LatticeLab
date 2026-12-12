#include "WelcomeView.hpp"

#include <format>

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

#include "RmlRuntime.hpp"

namespace Rgui {
namespace {

class ClickListener final : public Rml::EventListener {
public:
    explicit ClickListener(Rml::Element& container) : container_(container) {}
    void ProcessEvent(Rml::Event&) override {
        ++clicks_;
        if (auto* status = container_.GetElementById("welcome-status"))
            status->SetInnerRML(std::format("Clicks: {}", clicks_));
    }

private:
    Rml::Element& container_;
    int clicks_ = 0;
};

} // namespace

WelcomeView::WelcomeView() = default;

WelcomeView::~WelcomeView() { unmount(); }

std::filesystem::path WelcomeView::stylesheet() const { return RmlSession::resolveConfig("welcome.css"); }

void WelcomeView::mount(Rml::Element& container, PanelHost&) {
    unmount();
    container_ = &container;
    container_->SetInnerRML(R"rml(
<div class="welcome-root">
    <div class="welcome-card">
        <div class="welcome-accent"></div>
        <div class="welcome-title">LatticeLab</div>
        <div class="welcome-subtitle">RmlUi 6.3 + WebGPU native window</div>
        <input id="welcome-input" class="welcome-input" type="text" value="" />
        <div class="welcome-row">
            <button id="welcome-btn" class="welcome-btn">Click me</button>
            <span id="welcome-status" class="welcome-status">Ready</span>
        </div>
    </div>
</div>
)rml");
    if (auto* btn = container_->GetElementById("welcome-btn")) {
        listener_ = std::make_unique<ClickListener>(*container_);
        btn->AddEventListener(Rml::EventId::Click, listener_.get());
        button_ = btn;
    }
}

void WelcomeView::unmount() {
    if (button_ && listener_) button_->RemoveEventListener(Rml::EventId::Click, listener_.get());
    button_ = nullptr;
    listener_.reset();
    if (container_) {
        container_->SetInnerRML("");
        container_ = nullptr;
    }
}

} // namespace Rgui
