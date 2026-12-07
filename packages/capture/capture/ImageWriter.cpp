#include "ImageWriter.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
#include "stb/stb_image_write.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace Capture {
namespace {

std::string toLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

}

bool isSupportedImageExtension(std::string_view extension) noexcept {
    const std::string lower = toLowerAscii(extension);
    return lower == ".png" || lower == ".jpg" || lower == ".jpeg" || lower == ".bmp" || lower == ".tga";
}

std::string normalizedImageExtension(const std::filesystem::path& path) {
    const auto u8 = path.extension().u8string();
    return toLowerAscii(std::string(u8.begin(), u8.end()));
}

void writeImage(const std::filesystem::path& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
                int jpegQuality) {
    if (path.empty()) throw std::invalid_argument("Image path cannot be empty");
    if (width == 0 || height == 0) throw std::invalid_argument("Image dimensions must be positive");
    const size_t expected = size_t(width) * height * 4;
    if (rgba.size() != expected) throw std::invalid_argument("RGBA buffer size does not match width * height * 4");

    const std::string ext = normalizedImageExtension(path);
    if (!isSupportedImageExtension(ext))
        throw std::invalid_argument("Unsupported image extension '" + ext +
                                    "'; supported formats: .png, .jpg, .jpeg, .bmp, .tga");

    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);

    const auto u8 = path.u8string();
    const std::string file(u8.begin(), u8.end());
    const int w = static_cast<int>(width);
    const int h = static_cast<int>(height);

    int ok = 0;
    if (ext == ".png")
        ok = stbi_write_png(file.c_str(), w, h, 4, rgba.data(), w * 4);
    else if (ext == ".jpg" || ext == ".jpeg")
        ok = stbi_write_jpg(file.c_str(), w, h, 4, rgba.data(), std::clamp(jpegQuality, 1, 100));
    else if (ext == ".bmp")
        ok = stbi_write_bmp(file.c_str(), w, h, 4, rgba.data());
    else if (ext == ".tga")
        ok = stbi_write_tga(file.c_str(), w, h, 4, rgba.data());

    if (ok == 0) throw std::runtime_error("Failed to write image: " + file);
}

}
