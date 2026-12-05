#pragma once

#include <functional>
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
        parts().add<Vel>();
        // The forces the step began with live to its end (Verlet's previous forces): three versions.
        parts().add<Force>({.buffers = 3});
        parts().add<InvMass>();
        parts().add<DataId>({.buffers = 4});
    }

    /// Hook called on the simulation thread after a manual edit (e.g. from inspector/CLI) so readers see it while
    /// paused.
    void setOnEdited(std::function<void()> callback) { onEdited_ = std::move(callback); }
    void notifyEdited() const {
        if (onEdited_) onEdited_();
    }

private:
    std::function<void()> onEdited_;
};

} // namespace ClassicMD
