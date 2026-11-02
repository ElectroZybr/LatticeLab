#pragma once

#include <string_view>

#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

namespace ClassicMD {

/// The element of an atom: its row in AtomData.
struct DataId {
    using type = uint32_t;
    static constexpr std::string_view name = "DataId";
};

/// Atoms in parts: positions, velocities, forces, inverse masses and elements of every part.
class Atoms final : public ParticleDynamics::Particles {
public:
    explicit Atoms(Data::Parts::Shape shape) : Particles(shape) {
        parts().add<Pos>();
        parts().add<Vel>();
        // The forces the step began with live to its end (Verlet's previous forces): three versions.
        parts().add<Force>({.buffers = 3});
        parts().add<InvMass>();
        parts().add<DataId>();
    }
};

} // namespace ClassicMD
