#pragma once

#include <filesystem>

class WindowAPI;

namespace Rml {
class RenderInterface;
}

namespace Rgui {

/// Reference-counted lifecycle of Rml::Initialise / Rml::Shutdown and default system font registration.
class RmlSession final {
public:
    explicit RmlSession(Rml::RenderInterface* renderer = nullptr);
    ~RmlSession();

    RmlSession(const RmlSession&) = delete;
    RmlSession& operator=(const RmlSession&) = delete;

    void setActiveWindow(WindowAPI* window) noexcept;
    void clearActiveWindow(WindowAPI* window) noexcept;

    static std::filesystem::path resolveAsset(const std::filesystem::path& relative);

private:
    static bool loadDefaultFont();
};

} // namespace Rgui
