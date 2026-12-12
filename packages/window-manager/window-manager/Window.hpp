#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <actions/ActionRouter.hpp>

#include "FrameAPI.hpp"
#include "WindowAPI.hpp"
#include "WindowInput.hpp"

/// Logical window pairing a native WindowAPI backend with an optional FrameAPI renderer/UI stage.
struct ManagedWindow {
    std::string name;
    WindowAPI* native = nullptr;
    WindowAPI* shownNative = nullptr;
    FrameAPI* frame = nullptr;
    bool decorated = false;
    std::optional<glm::vec2> pendingPosition, pendingSize;
    std::optional<bool> pendingMaximized, pendingFullscreen;

    template<class T, class S>
    void apply(std::optional<T>& pending, void (WindowAPI::*setter)(S)) {
        if (auto value = std::exchange(pending, std::nullopt)) (native->*setter)(*value);
    }

    void minimize() {
        if (native) native->minimize();
    }
    void maximize() {
        if (native) native->setMaximized(!native->maximized());
    }
    void close() {
        if (native) native->requestClose();
    }
};

/// Host window loop: pumps events across all windows, feeds one shared WindowInput into ActionRouter,
/// and advances every active FrameAPI.
class WindowSystem final {
public:
    explicit WindowSystem(ActionRouter& router) : router_(router) { router_.registerInput(input_); }

    ~WindowSystem() { router_.unregisterInput(input_); }

    WindowSystem(const WindowSystem&) = delete;
    WindowSystem& operator=(const WindowSystem&) = delete;

    void setWindows(std::vector<ManagedWindow*> windows) { windows_ = std::move(windows); }
    const std::vector<ManagedWindow*>& windows() const noexcept { return windows_; }
    void setTarget(Lattice::NodeId target) { router_.setTarget(target); }

    ManagedWindow* findWindow(std::string_view name) const {
        ManagedWindow* fallback = nullptr;
        for (ManagedWindow* w : windows_) {
            if (!w || !w->native) continue;
            if (!name.empty()) {
                if (w->name == name) return w;
                continue;
            }
            if (w->native->shouldClose()) continue;
            if (w->native->focused()) return w;
            if (!fallback) fallback = w;
        }
        return name.empty() ? fallback : nullptr;
    }

    void run(const std::function<void()>& idle) {
        auto previous = std::chrono::steady_clock::now();
        while (!stop_) {
            idle();
            if (stop_) break;
            input_.beginFrame();
            bool active = false;
            const auto snapshot = windows_;
            for (ManagedWindow* win : snapshot) {
                if (!win || !win->native || win->native->shouldClose()) continue;
                active = true;
                win->native->pollEvents();
                const auto events = win->native->takeEvents();
                const InputCapture eaten = win->frame ? win->frame->processEvents(events) : InputCapture{};
                if (!win->native->focused()) continue;
                for (const auto& ev : events)
                    if (!eaten.blocks(ev)) input_.push(ev);
            }
            if (!active) break;
            router_.tick();
            const auto now = std::chrono::steady_clock::now();
            const float dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
            previous = now;
            const auto renderSnapshot = windows_;
            for (ManagedWindow* win : renderSnapshot)
                if (win && win->native && !win->native->shouldClose() && win->frame) win->frame->frame(dt);
        }
    }

    void requestStop() { stop_ = true; }

private:
    ActionRouter& router_;
    WindowInput input_;
    std::vector<ManagedWindow*> windows_;
    std::atomic<bool> stop_{false};
};
