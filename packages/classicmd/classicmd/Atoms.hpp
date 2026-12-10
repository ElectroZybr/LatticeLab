#pragma once

#include <functional>
#include <mutex>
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
        // Positions and kinds: working, next, published, and in-flight reader/copy buffers.
        parts().add<Pos>({.buffers = 8});
        // Extra versions prevent starvation across batched GPU steps and multi-device copies.
        parts().add<Vel>({.buffers = 4});
        // Forces live through the step (Verlet's previous forces) plus an extra buffer for copies.
        parts().add<Force>({.buffers = 4});
        parts().add<InvMass>();
        parts().add<DataId>({.buffers = 6});
    }

    /// Hook called on the simulation thread after a manual edit (e.g. from inspector/CLI) so readers see it while
    /// paused.
    void setOnEdited(std::function<void()> callback) {
        std::lock_guard lock(onEditedMutex_);
        onEdited_ = std::move(callback);
    }
    void notifyEdited() const {
        std::function<void()> callback;
        {
            std::lock_guard lock(onEditedMutex_);
            callback = onEdited_;
        }
        if (callback) callback();
    }

private:
    mutable std::mutex onEditedMutex_;
    std::function<void()> onEdited_;
};

} // namespace ClassicMD
