#pragma once

#include <cstdint>

namespace Data {

/// Цвет: 8 бит на канал, красный первым, как читает WGSL `unpack4x8unorm`; в конфигурации — "#RRGGBB(AA)" или [r, g,
/// b(, a)].
struct Color {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    friend bool operator==(const Color&, const Color&) = default;
};

static_assert(sizeof(Color) == 4);

}
