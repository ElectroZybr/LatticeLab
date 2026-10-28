#pragma once

#include <string_view>

#include <particledynamics/ParticleStorage.hpp>

namespace ClassicMD {

/// The element of an atom: its row in AtomData.
struct DataId {
    using type = uint32_t;
    static constexpr std::string_view name = "DataId";
};
struct Energy { using type = float; };
struct Charge { using type = float; };
struct Valence { using type = uint8_t; };

class AtomStorage final : public ParticleDynamics::ParticleStorage {
public:
    AtomStorage() {
        addCol<DataId>();
        addCol<Energy>();
        addCol<Charge>();
        addCol<Valence>();
    }
};

} // namespace ClassicMD