#pragma once

#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/EventListener.h>

namespace Rgui {

/// RAII RmlUi event listener scope that safely skips destroyed/detached DOM elements on teardown.
class EventScope final {
public:
    EventScope() = default;
    ~EventScope() { clear(); }
    EventScope(const EventScope&) = delete;
    EventScope& operator=(const EventScope&) = delete;
    EventScope(EventScope&&) noexcept = default;
    EventScope& operator=(EventScope&& o) noexcept {
        if (this != &o) {
            clear();
            entries_ = std::move(o.entries_);
        }
        return *this;
    }

    void on(Rml::Element& el, Rml::EventId id, std::function<void(Rml::Event&)> fn, bool capture = false) {
        if (!fn) return;
        auto e = std::make_unique<Entry>(el.GetObserverPtr(), id, capture, std::move(fn));
        el.AddEventListener(id, e.get(), capture);
        entries_.push_back(std::move(e));
    }
    void on(Rml::Element* el, Rml::EventId id, std::function<void(Rml::Event&)> fn, bool capture = false) {
        if (el) on(*el, id, std::move(fn), capture);
    }

    bool empty() const noexcept { return entries_.empty(); }
    size_t size() const noexcept { return entries_.size(); }

    void clear() noexcept {
        for (auto& e : entries_)
            if (e->target) e->target->RemoveEventListener(e->id, e.get(), e->capture);
        entries_.clear();
    }

private:
    struct Entry final : Rml::EventListener {
        Rml::ObserverPtr<Rml::Element> target;
        Rml::EventId id;
        bool capture;
        std::function<void(Rml::Event&)> fn;
        Entry(Rml::ObserverPtr<Rml::Element> t, Rml::EventId i, bool c, std::function<void(Rml::Event&)> f)
            : target(std::move(t)), id(i), capture(c), fn(std::move(f)) {}
        void ProcessEvent(Rml::Event& ev) override {
            if (auto f = fn) f(ev);
        }
    };
    std::vector<std::unique_ptr<Entry>> entries_;
};

} // namespace Rgui
