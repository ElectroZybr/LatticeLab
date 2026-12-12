#include "Host.hpp"

#include <algorithm>

namespace Rgui {

Host::Host(Wgpu::Device& device, ActionRouter& router) : router_(router), renderer_(device), session_(&renderer_) {}

Host::~Host() { setInputs({}); }

void Host::setInputs(std::vector<InputAPI*> inputs) {
    for (InputAPI* input : inputs_)
        if (std::ranges::find(inputs, input) == inputs.end()) router_.unregisterInput(*input);
    for (InputAPI* input : inputs) router_.registerInput(*input);
    inputs_ = std::move(inputs);
}

void Host::run(const std::function<void()>& idle) {
    while (!stop_) {
        idle();
        std::vector<GuiWindow*> open;
        open.reserve(windows_.size());
        for (GuiWindow* window : windows_) {
            if (!window || window->shouldClose()) continue;
            window->native().pollEvents();
            open.push_back(window);
        }
        if (open.empty()) break;

        bool uiTyping = false;
        for (GuiWindow* window : open) {
            window->processEvents();
            uiTyping = uiTyping || window->wantsKeyboard();
        }
        if (!uiTyping) router_.tick();

        for (GuiWindow* window : open) window->render();
    }
}

} // namespace Rgui
