#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>

#include <lattice-tools/Color.hpp>
#include <lattice-tools/TableAPI.hpp>

namespace Data {

/// Цвет: 8 бит на канал, красный первым, как читает WGSL `unpack4x8unorm`; в конфигурации — "#RRGGBB(AA)" или [r, g,
/// b(, a)].
struct Color {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    friend bool operator==(const Color&, const Color&) = default;
};

static_assert(sizeof(Color) == 4);

}

/// Ячейка-цвет как значение: "#rrggbb" (непрозрачный) или "#rrggbbaa"; принимает их же или [r, g, b(, a)] в 0..1.
template<>
struct Lattice::CellTraits<Data::Color> {
    static constexpr BinaryColumnType binaryType = BinaryColumnType::Rgba8;
    static void writeBinary(const Data::Color& cell, std::byte* dst) noexcept {
        std::memcpy(dst, &cell, sizeof(Data::Color));
    }
    static Value toValue(const Data::Color& cell) {
        if (cell.a == 255) return Value{std::format("#{:02x}{:02x}{:02x}", cell.r, cell.g, cell.b)};
        return Value{std::format("#{:02x}{:02x}{:02x}{:02x}", cell.r, cell.g, cell.b, cell.a)};
    }
    static Data::Color fromValue(const Value& value) {
        std::array<uint8_t, 4> channels{255, 255, 255, 255};
        if (value.is<std::string>()) {
            const auto& text = value.require<std::string>();
            const auto rgba = parseHexColor(text);
            if (!rgba) throw Exception<Data::Color>("'{}' is not a color: expected #RRGGBB or #RRGGBBAA", text);
            for (size_t i = 0; i < 4; ++i) channels[i] = uint8_t(*rgba >> (24 - 8 * i));
        } else if (value.is<Array>()) {
            const auto& items = value.require<Array>();
            if (items.size() != 3 && items.size() != 4) throw Exception<Data::Color>("a color has 3 or 4 channels");
            for (size_t i = 0; i < items.size(); ++i) {
                const double channel = CellTraits<double>::fromValue(items[i]);
                if (!(channel >= 0.0 && channel <= 1.0))
                    throw Exception<Data::Color>("{} is not a channel in 0..1", channel);
                channels[i] = uint8_t(std::lround(channel * 255.0));
            }
        } else
            throw Exception<Data::Color>("expected a color: \"#RRGGBB\" or [r, g, b]");
        return {channels[0], channels[1], channels[2], channels[3]};
    }
};
