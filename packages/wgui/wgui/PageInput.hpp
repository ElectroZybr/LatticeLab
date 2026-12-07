#pragma once

#include <actions/InputState.hpp>
#include <set>
#include <string>

namespace Wgui {

// The keys and mouse of the workspace page, reported by name over the protocol: a key is its W3C `code`, a modifier
// of either side its `key`, the mouse MouseLeft, MouseRight, MouseMiddle, MouseDelta, MouseWheel and MousePos.
// Names nobody binds are dropped. Host thread only.
class PageInput final : public InputAPI {
public:
    void registerTriggers(TriggerRegistry& triggers) override {
        triggers_ = &triggers;
        auto add = [&](std::string_view name, InputKind kind) {
            if (const auto id = triggers.find(name); TriggerRegistry::valid(id)) return id;
            return triggers.create({.name = std::string(name), .kind = kind});
        };
        for (const auto* button : {"MouseLeft", "MouseRight", "MouseMiddle"}) add(button, InputKind::Button);
        position_ = add("MousePos", InputKind::Axis2);
        delta_ = add("MouseDelta", InputKind::Axis2);
        wheel_ = add("MouseWheel", InputKind::Axis);
    }

    bool down(TriggerId id) const override { return state_.down(id); }
    bool pressed(TriggerId id) const override { return state_.pressed(id); }
    bool released(TriggerId id) const override { return state_.released(id); }
    double axis(TriggerId id) const override { return state_.axis(id); }
    glm::vec2 axis2(TriggerId id) const override { return state_.axis2(id); }

    void button(const std::string& name, bool down) {
        if (!triggers_) return;
        const auto id = triggers_->find(name);
        if (!TriggerRegistry::valid(id)) return;
        // A tap shorter than a tick still reaches the router pressed: the release waits for the next frame.
        if (!down && state_.pressed(id)) {
            later_.insert(id);
            return;
        }
        state_.button(id, down);
        if (down)
            held_.insert(id);
        else
            held_.erase(id);
    }

    void move(glm::vec2 delta, glm::vec2 position) {
        state_.addAxis2(delta_, delta);
        positionValue_ = position;
        state_.setAxis2(position_, position);
    }

    void wheel(double amount) { state_.addAxis(wheel_, amount); }

    // A page that went away leaves nothing pressed.
    void releaseAll() {
        for (const auto id : held_) state_.button(id, false);
        held_.clear();
        later_.clear();
    }

    // After the router has read the frame: deltas start again, the cursor stays where it is.
    void beginFrame() {
        state_.beginFrame();
        state_.setAxis2(position_, positionValue_);
        for (const auto id : later_) state_.button(id, false);
        later_.clear();
    }

private:
    TriggerRegistry* triggers_ = nullptr;
    InputState state_;
    std::set<TriggerId> held_;
    std::set<TriggerId> later_;
    TriggerId position_ = InvalidTriggerId;
    TriggerId delta_ = InvalidTriggerId;
    TriggerId wheel_ = InvalidTriggerId;
    glm::vec2 positionValue_{};
};

}
