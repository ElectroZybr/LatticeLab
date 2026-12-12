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
    struct FontSet {
        const char* regular;
        const char* medium;
        const char* bold;
    };
    static constexpr std::array candidates{
#if defined(_WIN32)
        FontSet{"C:/Windows/Fonts/segoeui.ttf", nullptr, "C:/Windows/Fonts/segoeuib.ttf"},
        FontSet{"C:/Windows/Fonts/arial.ttf", nullptr, "C:/Windows/Fonts/arialbd.ttf"},
#elif defined(__APPLE__)
        FontSet{"/System/Library/Fonts/Supplemental/Arial.ttf", nullptr,
                "/System/Library/Fonts/Supplemental/Arial Bold.ttf"},
        FontSet{"/System/Library/Fonts/Helvetica.ttc", nullptr, nullptr},
#else
        FontSet{"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Medium.ttf",
                "/usr/share/fonts/noto/NotoSans-Bold.ttf"},
        FontSet{"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                "/usr/share/fonts/truetype/noto/NotoSans-Medium.ttf",
                "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"},
        FontSet{"/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf", nullptr, nullptr},
        FontSet{"/usr/share/fonts/liberation/LiberationSans-Regular.ttf", nullptr,
                "/usr/share/fonts/liberation/LiberationSans-Bold.ttf"},
        FontSet{"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", nullptr,
                "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"},
        FontSet{"/usr/share/fonts/TTF/DejaVuSans.ttf", nullptr, "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"},
        FontSet{"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", nullptr,
                "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
#endif
    };
    for (const auto& [regular, medium, bold] : candidates) {
        if (!std::filesystem::exists(regular)) continue;
        if (!Rml::LoadFontFace(regular, "sans-serif", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Normal,
                               true))
            continue;
        if (medium && std::filesystem::exists(medium))
            Rml::LoadFontFace(medium, "sans-serif", Rml::Style::FontStyle::Normal,
                              static_cast<Rml::Style::FontWeight>(500), false);
        if (bold && std::filesystem::exists(bold))
            Rml::LoadFontFace(bold, "sans-serif", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Bold, false);
        return true;
    }
    return false;
}

} // namespace Rgui
