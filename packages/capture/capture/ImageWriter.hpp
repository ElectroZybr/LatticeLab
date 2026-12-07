#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace Capture {

/// True for supported image extensions (.png, .jpg, .jpeg, .bmp, .tga), case-insensitive.
bool isSupportedImageExtension(std::string_view extension) noexcept;

/// Lowercase ASCII extension (including leading '.'), or empty if `path` has none.
std::string normalizedImageExtension(const std::filesystem::path& path);

/// Encodes tightly packed RGBA8 pixels (`width * height * 4` bytes) and writes them to `path`.
/// Format is chosen by file extension (.png, .jpg, .jpeg, .bmp, .tga). Creates parent directories.
void writeImage(const std::filesystem::path& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgba,
                int jpegQuality = 92);

}
