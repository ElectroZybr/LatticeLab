#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

class WindowAPI;

namespace Rml {
class RenderInterface;
}

namespace Rgui {

/// Reference-counted lifecycle of Rml::Initialise / Rml::Shutdown, font loading, and Cyrillic fallback registration.
class RmlSession final {
public:
    explicit RmlSession(Rml::RenderInterface* renderer = nullptr);
    ~RmlSession();

    RmlSession(const RmlSession&) = delete;
    RmlSession& operator=(const RmlSession&) = delete;

    void setActiveWindow(WindowAPI* window) noexcept;
    void clearActiveWindow(WindowAPI* window) noexcept;

    bool ensureFontLoaded(std::string_view family);
    static std::filesystem::path resolveConfig(const std::filesystem::path& relative);

private:
    static bool loadDefaultFonts();
    static void scanConfigFonts();
};

} // namespace Rgui
