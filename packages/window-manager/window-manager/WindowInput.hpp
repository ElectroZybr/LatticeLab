#pragma once

#include <set>
#include <string>
#include <string_view>

#include <actions/InputState.hpp>
#include "WindowEvent.hpp"

/// Unified InputAPI translating WindowEvent streams from native windows into ActionRouter triggers.
/// One instance on WindowSystem (per host, not per window) avoids per-window cursor accumulation.
class WindowInput final : public InputAPI {
public:
    void registerTriggers(TriggerRegistry& triggers) override {
        triggers_ = &triggers;
        auto add = [&](std::string_view name, InputKind kind) {
            if (const auto id = triggers.find(name); TriggerRegistry::valid(id)) return id;
            return triggers.create({.name = std::string(name), .kind = kind});
        };
        for (const auto* btn : {"MouseLeft", "MouseRight", "MouseMiddle", "MouseX1", "MouseX2"})
            add(btn, InputKind::Button);
        for (const auto* mod : {"Control", "Shift", "Alt", "Meta", "Mod"}) add(mod, InputKind::Button);
        position_ = add("MousePos", InputKind::Axis2);
        delta_ = add("MouseDelta", InputKind::Axis2);
        wheel_ = add("MouseWheel", InputKind::Axis);
    }

    bool down(TriggerId id) const override { return state_.down(id); }
    bool pressed(TriggerId id) const override { return state_.pressed(id); }
    bool released(TriggerId id) const override { return state_.released(id); }
    double axis(TriggerId id) const override { return state_.axis(id); }
    glm::vec2 axis2(TriggerId id) const override { return state_.axis2(id); }

    void button(std::string_view name, bool isDown) {
        if (!triggers_ || name.empty()) return;
        const auto id = triggers_->find(name);
        if (!TriggerRegistry::valid(id)) return;
        if (!isDown && state_.pressed(id)) {
            later_.insert(id);
            return;
        }
        state_.button(id, isDown);
        if (isDown)
            held_.insert(id);
        else
            held_.erase(id);
    }

    void move(glm::vec2 delta, glm::vec2 position) {
        state_.addAxis2(delta_, delta);
        positionValue_ = position;
        positionInitialized_ = true;
        state_.setAxis2(position_, position);
    }

    void wheel(double amount) { state_.addAxis(wheel_, amount); }

    void push(const WindowEvent& ev) {
        switch (ev.kind) {
        case WindowEvent::Kind::Key:
            if (!ev.repeat) {
                button(ev.keyCode, ev.pressed);
                syncModifiers(ev.mods);
            }
            break;
        case WindowEvent::Kind::MouseButton:
            button(mouseButtonName(ev.button), ev.pressed);
            syncModifiers(ev.mods);
            break;
        case WindowEvent::Kind::MouseMove: {
            const glm::vec2 pos{ev.x, ev.y};
            const glm::vec2 delta = positionInitialized_ ? (pos - positionValue_) : glm::vec2{};
            move(delta, pos);
            break;
        }
        case WindowEvent::Kind::MouseWheel: wheel(static_cast<double>(ev.y)); break;
        case WindowEvent::Kind::Focus:
            if (!ev.pressed) releaseAll();
            break;
        case WindowEvent::Kind::MouseLeave: positionInitialized_ = false; break;
        case WindowEvent::Kind::Char: break;
        }
    }

    void releaseAll() {
        for (const auto id : held_) state_.button(id, false);
        held_.clear();
        later_.clear();
        positionInitialized_ = false;
    }

    void beginFrame() {
        state_.beginFrame();
        state_.setAxis2(position_, positionValue_);
        for (const auto id : later_) state_.button(id, false);
        later_.clear();
    }

private:
    static std::string_view mouseButtonName(int idx) noexcept {
        switch (idx) {
        case 0: return "MouseLeft";
        case 1: return "MouseRight";
        case 2: return "MouseMiddle";
        case 3: return "MouseX1";
        case 4: return "MouseX2";
        default: return {};
        }
    }

    void syncModifiers(uint8_t mods) {
        const bool ctrl = (mods & WindowMod::Ctrl) != 0;
        const bool shift = (mods & WindowMod::Shift) != 0;
        const bool alt = (mods & WindowMod::Alt) != 0;
        const bool super = (mods & WindowMod::Super) != 0;
        button("Control", ctrl);
        button("Shift", shift);
        button("Alt", alt);
        button("Meta", super);
#if defined(__APPLE__)
        button("Mod", super);
#else
        button("Mod", ctrl);
#endif
    }

    TriggerRegistry* triggers_ = nullptr;
    InputState state_;
    std::set<TriggerId> held_;
    std::set<TriggerId> later_;
    TriggerId position_ = InvalidTriggerId;
    TriggerId delta_ = InvalidTriggerId;
    TriggerId wheel_ = InvalidTriggerId;
    glm::vec2 positionValue_{};
    bool positionInitialized_ = false;
};
