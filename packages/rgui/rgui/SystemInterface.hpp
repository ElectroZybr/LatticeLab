#pragma once

#include <chrono>

#include <RmlUi/Core/SystemInterface.h>

class WindowAPI;

namespace Rgui {

class SystemInterface final : public Rml::SystemInterface {
public:
    SystemInterface();

    void setActiveWindow(WindowAPI* window) noexcept { activeWindow_ = window; }
    WindowAPI* activeWindow() const noexcept { return activeWindow_; }

    double GetElapsedTime() override;
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override;
    void SetMouseCursor(const Rml::String& cursorName) override;
    void SetClipboardText(const Rml::String& text) override;
    void GetClipboardText(Rml::String& text) override;
    void JoinPath(Rml::String& translated_path, const Rml::String& document_path, const Rml::String& path) override;

private:
    std::chrono::steady_clock::time_point start_;
    WindowAPI* activeWindow_ = nullptr;
};

} // namespace Rgui
