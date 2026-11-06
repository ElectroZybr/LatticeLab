#pragma once

#include <array>
#include <string_view>
#include <data/Color.hpp>
#include <data/Rows.hpp>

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

/// The properties of an element: the columns of one field, a row per element.
struct ElementRow { using Columns = std::tuple<Element, Mass, Valence, Color, Radius>; };

/// The elements, by name (`Element`): a table of one part in the memory of the simulation's CPU.
class AtomData final : public Data::Rows {
public:
    explicit AtomData(Transfer::DomainAPI& memory) : Rows(memory) {
        add<ElementRow>();
        setKey<Element>();
    }
};

}
