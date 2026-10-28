#pragma once

#include <array>
#include <string_view>
#include <stddata/Color.hpp>
#include <stddata/NamedSoA.hpp>

#include "AtomStorage.hpp"

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};

struct Mass { using type = float; };

/// How an element is usually drawn: its color and radius (config/Atoms/VisualData.tsv).
struct Color {
    using type = StdData::Color;
    static constexpr std::string_view name = "Color";
};

struct Radius {
    using type = float;
    static constexpr std::string_view name = "Radius";
};

class AtomData final : public StdData::NamedSoA {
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
