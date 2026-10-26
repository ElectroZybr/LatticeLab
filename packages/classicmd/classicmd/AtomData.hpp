#pragma once

#include <array>
#include <string_view>
#include <stddata/NamedSoA.hpp>

#include "AtomStorage.hpp"

namespace ClassicMD {

struct Element {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};

struct Mass { using type = float; };

class AtomData final : public StdData::NamedSoA {
public:
    AtomData() {
        addCol<Element>();
        addCol<Mass>();
        addCol<Valence>();
        setKey<Element>();
    }
};

}
