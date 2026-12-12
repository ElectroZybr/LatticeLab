#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include "../WindowAPI.hpp"

namespace WindowManager::Platform {

inline std::wstring toWide(std::string_view u) {
    if (u.empty()) return {};
    std::wstring w(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, u.data(), int(u.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.data(), int(u.size()), w.data(), int(w.size()));
    return w;
}

inline std::optional<std::filesystem::path> showFileDialog(GLFWwindow* win, const FileDialogOptions& opt, bool save) {
    wchar_t buf[4096]{};
    std::wstring initDir;
    if (!opt.defaultPath.empty()) {
        std::error_code ec;
        const bool isDir = std::filesystem::is_directory(opt.defaultPath, ec);
        initDir = (isDir ? opt.defaultPath : opt.defaultPath.parent_path()).wstring();
        if (!isDir) wcsncpy_s(buf, opt.defaultPath.filename().wstring().c_str(), _TRUNCATE);
    }
    std::wstring filter = opt.filters.empty() ? std::wstring(L"All Files\0*.*\0", 14) : std::wstring{};
    for (const auto& f : opt.filters) {
        const auto wf = toWide(f);
        filter.append(wf).push_back(L'\0');
        filter.append(wf.find_first_of(L"*.") == std::wstring::npos ? L"*." + wf : wf).push_back(L'\0');
    }
    if (!opt.filters.empty()) filter.push_back(L'\0');
    const std::wstring title = toWide(opt.title);
    OPENFILENAMEW ofn{sizeof(ofn), win ? glfwGetWin32Window(win) : nullptr};
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf;
    ofn.nMaxFile = DWORD(std::size(buf));
    ofn.lpstrInitialDir = initDir.empty() ? nullptr : initDir.c_str();
    ofn.lpstrTitle = title.empty() ? nullptr : title.c_str();
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (!(save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn))) return std::nullopt;
    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(n > 0 ? size_t(n - 1) : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, buf, -1, utf8.data(), n, nullptr, nullptr);
    return std::filesystem::path(utf8);
}

} // namespace WindowManager::Platform
