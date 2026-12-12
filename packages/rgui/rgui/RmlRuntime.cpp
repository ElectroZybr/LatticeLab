#include "RmlRuntime.hpp"

#include <array>
#include <mutex>

#include <RmlUi/Core.h>
#include <lattice-tools/Exception.hpp>

#include "SystemInterface.hpp"

namespace Rgui {
namespace {

std::mutex sessionMutex;
int sessionRefs = 0;
SystemInterface* systemInterface = nullptr;

} // namespace

RmlSession::RmlSession(Rml::RenderInterface* renderer) {
    std::scoped_lock lock(sessionMutex);
    if (sessionRefs == 0) {
        systemInterface = new SystemInterface();
        Rml::SetSystemInterface(systemInterface);
        if (renderer) Rml::SetRenderInterface(renderer);
        if (!Rml::Initialise()) {
            delete systemInterface;
            systemInterface = nullptr;
            throw Lattice::Exception<RmlSession>("failed to initialise RmlUi");
        }
        loadDefaultFont();
    } else if (renderer) {
        Rml::SetRenderInterface(renderer);
    }
    ++sessionRefs;
}

RmlSession::~RmlSession() {
    std::scoped_lock lock(sessionMutex);
    if (--sessionRefs == 0) {
        Rml::Shutdown();
        Rml::SetRenderInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        delete systemInterface;
        systemInterface = nullptr;
    }
}

void RmlSession::setActiveWindow(WindowAPI* window) noexcept {
    if (systemInterface) systemInterface->setActiveWindow(window);
}

void RmlSession::clearActiveWindow(WindowAPI* window) noexcept {
    if (systemInterface && systemInterface->activeWindow() == window) systemInterface->setActiveWindow(nullptr);
}

std::filesystem::path RmlSession::resolveAsset(const std::filesystem::path& relative) {
    if (relative.is_absolute() && std::filesystem::exists(relative)) return relative;
    const auto bundled = std::filesystem::current_path() / "packages" / "rgui" / "assets" / relative;
    if (std::filesystem::exists(bundled)) return bundled;
    return std::filesystem::path(RGUI_ASSETS) / relative;
}

bool RmlSession::loadDefaultFont() {
    struct FontPair {
        const char* regular;
        const char* bold;
    };
    static constexpr std::array candidates{
#if defined(_WIN32)
        FontPair{"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/segoeuib.ttf"},
        FontPair{"C:/Windows/Fonts/arial.ttf", "C:/Windows/Fonts/arialbd.ttf"},
#elif defined(__APPLE__)
        FontPair{"/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Supplemental/Arial Bold.ttf"},
        FontPair{"/System/Library/Fonts/Helvetica.ttc", nullptr},
#else
        FontPair{"/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                 "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                 "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
                 "/usr/share/fonts/liberation/LiberationSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                 "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"},
        FontPair{"/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf", nullptr},
#endif
    };
    for (const auto& [regular, bold] : candidates) {
        if (!std::filesystem::exists(regular)) continue;
        if (!Rml::LoadFontFace(regular, "sans-serif", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Normal,
                               true))
            continue;
        if (bold && std::filesystem::exists(bold))
            Rml::LoadFontFace(bold, "sans-serif", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Bold, false);
        return true;
    }
    return false;
}

} // namespace Rgui
