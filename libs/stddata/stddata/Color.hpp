#pragma once

#include <cstdint>

namespace StdData {

/// A color cell: 8 bits per channel, red first — the layout WGSL `unpack4x8unorm` reads.
/// The configuration writes it as "#RRGGBB", "#RRGGBBAA" or [r, g, b(, a)] in 0..1.
struct Color {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    friend bool operator==(const Color&, const Color&) = default;
};

static_assert(sizeof(Color) == 4);

}
