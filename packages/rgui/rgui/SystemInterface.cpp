#include "SystemInterface.hpp"

#include <lattice-messages/Messages.hpp>
#include <shell/WindowAPI.hpp>

#include "InputMap.hpp"

namespace Rgui {

SystemInterface::SystemInterface() : start_(std::chrono::steady_clock::now()) {}

double SystemInterface::GetElapsedTime() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
}

bool SystemInterface::LogMessage(Rml::Log::Type type, const Rml::String& message) {
    if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT)
        Lattice::Message::error("Rgui", "{}", message);
    else if (type == Rml::Log::LT_WARNING)
        Lattice::Message::warning("Rgui", "{}", message);
    return true;
}

void SystemInterface::SetMouseCursor(const Rml::String& cursorName) {
    if (activeWindow_) activeWindow_->setCursor(toWindowCursor(cursorName));
}

void SystemInterface::SetClipboardText(const Rml::String& text) {
    if (activeWindow_) activeWindow_->setClipboardText(text);
}

void SystemInterface::GetClipboardText(Rml::String& text) {
    if (activeWindow_) text = activeWindow_->clipboardText();
}

} // namespace Rgui
