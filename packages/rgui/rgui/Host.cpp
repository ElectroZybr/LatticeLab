#include "Host.hpp"

#include <algorithm>
#include <chrono>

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
    auto previous = std::chrono::steady_clock::now();
    while (!stop_) {
        idle();
        std::vector<Stage*> open;
        open.reserve(stages_.size());
        for (Stage* stage : stages_) {
            if (!stage || stage->shouldClose()) continue;
            stage->native().pollEvents();
            open.push_back(stage);
        }
        if (open.empty()) break;

        bool uiTyping = false;
        for (Stage* stage : open) {
            stage->processEvents();
            uiTyping = uiTyping || stage->wantsKeyboard();
        }
        if (!uiTyping) router_.tick();

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
        previous = now;

        for (Stage* stage : open) stage->render(dt);
    }
}

} // namespace Rgui
