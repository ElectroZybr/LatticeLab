#pragma once

#include <CoreFoundation/CoreFoundation.h>
#include <CoreText/CoreText.h>

#include <string>

namespace Theme::Platform {
namespace detail {

inline std::string toStdString(CFStringRef str) {
    if (!str) return {};
    const CFIndex length = CFStringGetLength(str);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string buffer(static_cast<size_t>(maxSize), '\0');
    if (!CFStringGetCString(str, buffer.data(), maxSize, kCFStringEncodingUTF8)) return {};
    buffer.resize(std::char_traits<char>::length(buffer.c_str()));
    return buffer;
}

inline bool isMonospace(CFStringRef family) {
    const void* keys[] = {kCTFontFamilyNameAttribute};
    const void* values[] = {family};
    CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    if (!attrs) return false;
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(attrs);
    CFRelease(attrs);
    if (!desc) return false;
    bool mono = false;
    if (CFTypeRef traitsRef = CTFontDescriptorCopyAttribute(desc, kCTFontTraitsAttribute)) {
        if (CFGetTypeID(traitsRef) == CFDictionaryGetTypeID()) {
            const auto* traits = static_cast<CFDictionaryRef>(traitsRef);
            if (CFTypeRef symbolic = CFDictionaryGetValue(traits, kCTFontSymbolicTrait);
                symbolic && CFGetTypeID(symbolic) == CFNumberGetTypeID()) {
                int32_t flags = 0;
                if (CFNumberGetValue(static_cast<CFNumberRef>(symbolic), kCFNumberSInt32Type, &flags))
                    mono = (static_cast<uint32_t>(flags) & kCTFontMonoSpaceTrait) != 0;
            }
        }
        CFRelease(traitsRef);
    }
    CFRelease(desc);
    return mono;
}

inline std::string queryUiFontFamily(CTFontUIFontType type) {
    CTFontRef font = CTFontCreateUIFontForLanguage(type, 0.0, nullptr);
    if (!font) return {};
    CFStringRef family = CTFontCopyFamilyName(font);
    auto result = toStdString(family);
    if (family) CFRelease(family);
    CFRelease(font);
    return result;
}

}

inline SystemFonts systemFonts() {
    SystemFonts result;
    CFArrayRef families = CTFontManagerCopyAvailableFontFamilyNames();
    if (families) {
        const CFIndex count = CFArrayGetCount(families);
        for (CFIndex i = 0; i < count; ++i) {
            const auto family = static_cast<CFStringRef>(CFArrayGetValueAtIndex(families, i));
            auto name = detail::toStdString(family);
            if (name.empty()) continue;
            result.all.push_back(name);
            if (detail::isMonospace(family)) result.mono.push_back(std::move(name));
        }
        CFRelease(families);
    }
    result.defaultUi = detail::queryUiFontFamily(kCTFontUIFontSystem);
    result.defaultMono = detail::queryUiFontFamily(kCTFontUIFontUserFixedPitch);
    return result;
}

}
