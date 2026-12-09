#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <string>

namespace Theme::Platform {
namespace detail {

inline std::string utf8FromWide(const wchar_t* wide) {
    if (!wide || !*wide) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string result(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, result.data(), needed, nullptr, nullptr);
    return result;
}

inline int CALLBACK collectFont(const LOGFONTW* font, const TEXTMETRICW*, DWORD, LPARAM param) {
    if (!font || font->lfFaceName[0] == L'\0' || font->lfFaceName[0] == L'@') return 1;
    auto* out = reinterpret_cast<SystemFonts*>(param);
    auto name = utf8FromWide(font->lfFaceName);
    if (name.empty()) return 1;
    out->all.push_back(name);
    if ((font->lfPitchAndFamily & FIXED_PITCH) != 0) out->mono.push_back(std::move(name));
    return 1;
}

inline std::string queryDefaultUiFont() {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) return {};
    return utf8FromWide(metrics.lfMessageFont.lfFaceName);
}

}

inline SystemFonts systemFonts() {
    SystemFonts result;
    if (HDC dc = GetDC(nullptr)) {
        LOGFONTW query{};
        query.lfCharSet = DEFAULT_CHARSET;
        EnumFontFamiliesExW(dc, &query, &detail::collectFont, reinterpret_cast<LPARAM>(&result), 0);
        ReleaseDC(nullptr, dc);
    }
    result.defaultUi = detail::queryDefaultUiFont();
    if (std::ranges::find(result.mono, "Consolas") != result.mono.end())
        result.defaultMono = "Consolas";
    else if (!result.mono.empty())
        result.defaultMono = result.mono.front();
    return result;
}

}
