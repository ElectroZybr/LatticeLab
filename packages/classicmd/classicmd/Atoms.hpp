#pragma once

#include <cstdint>
#include <string_view>

#include <particledynamics/Fields.hpp>
#include <particledynamics/Particles.hpp>

namespace ClassicMD {

/// The element of an atom: its row in AtomData (shared tag from ParticleDynamics).
using DataId = ::DataId;

/// Atoms in parts: positions, velocities, forces, inverse masses and elements of every part.
class Atoms final : public ParticleDynamics::Particles {
public:
    explicit Atoms(Data::Table::Shape shape) : Particles(shape) {
        // Базово по 2 буфера на поле; при одновременных внешних читателях Compute расширяет и сжимает пул сам.
        parts().add<Pos>();
        parts().add<Vel>();
        parts().add<Force>();
        parts().add<InvMass>();
        parts().add<DataId>();
    }
};

} // namespace ClassicMD
