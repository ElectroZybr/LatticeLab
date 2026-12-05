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
    explicit Atoms(Data::Table::Shape shape) : Particles(shape) {
        // Positions and kinds: the working version, the next one, the published one and one being
        // delivered to readers.
        parts().add<Pos>({.buffers = 4});
        parts().add<Vel>({.buffers = 3});
        // The forces the step began with live to its end (Verlet's previous forces): three versions.
        parts().add<Force>({.buffers = 3});
        parts().add<InvMass>({.buffers = 3});
        parts().add<DataId>({.buffers = 4});
    }
};

} // namespace ClassicMD
