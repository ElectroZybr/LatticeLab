#pragma once

#include <array>
#include <string_view>
#include <data/Color.hpp>
#include <data/NamedSoA.hpp>

#include "Atoms.hpp"

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};

struct Mass { using type = float; };
struct Valence { using type = uint8_t; };

/// How an element is usually drawn: its color and radius (config/Atoms/VisualData.tsv).
struct Color {
    using type = Data::Color;
    static constexpr std::string_view name = "Color";
};

struct Radius {
    using type = float;
    static constexpr std::string_view name = "Radius";
};

class AtomData final : public Data::NamedSoA {
public:
    AtomData() {
        addCol<Element>();
        addCol<Mass>();
        addCol<Valence>();
        addCol<Color>();
        addCol<Radius>();
        setKey<Element>();
    }
};

}
