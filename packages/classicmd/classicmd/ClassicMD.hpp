#pragma once

#include <atomic>
#include <chrono>

#include <algorithm>
#include <vector>

#include <boundaries/BoundarySource.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Queue.hpp>
#include <transfercpu/Storage.hpp>
#include <glm/vec3.hpp>

#include "AtomStorage.hpp"
#include "Domain.hpp"

namespace ClassicMD {

/// Classical MD simulation. A step is its integrator's step: the scheme runs the step
/// pipeline (boundaries, forces) between its halves. The integrator is assigned, not owned
/// (setIntegrator): replacing it leaves the simulation running; without one a step does
/// nothing. run() steps with a fixed period until requestStop(); composition decides
/// whether it runs as a service.
///
/// The thread running run() owns the state. Everything else changes it through the
/// command queue it serves: extra steps and parameters run between steps. Without run()
/// commands execute at once on their callers, one at a time.
///
/// Readers get the state as published data: after every step the simulation publishes its
/// positions and kinds, and its boundaries when the box or the shape changed, into
/// host memory of `host`. It does not know who reads them.
class ClassicMD final : public ParticleDynamics::ParticleSourceAPI, public Boundaries::BoundarySourceAPI {
public:
    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : ClassicMD(atoms, commands, host, nullptr, period) {}

    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host, const Domain& domain,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : ClassicMD(atoms, commands, host, &domain, period) {}

    /// Use `integrator` from the next step; returns once the current step is over, so the
    /// old one may go right after.
    void setIntegrator(ParticleDynamics::IntegratorAPI* integrator) {
        commands_.call([&] { integrator_ = integrator; });
    }

    ParticleDynamics::IntegratorAPI* integrator() const noexcept { return integrator_; }

    /// One step, on the owner thread (from run() or a command).
    void step() {
        if (!integrator_) return;
        integrator_->step();
        ++steps_;
        publish();
    }

    /// Publishes what changed since the last publication; step() calls it.
    void publish() {
        ParticleDynamics::publishColumns<Pos::X, Pos::Y, Pos::Z>(positions_, host_, atoms_);
        const auto kinds = atoms_.span<DataId>();
        if (!kindsPublished_ || !std::ranges::equal(kinds, publishedKinds_)) {
            ParticleDynamics::publishColumns<DataId>(kinds_, host_, atoms_);
            publishedKinds_.assign(kinds.begin(), kinds.end());
            kindsPublished_ = true;
        }
        if (domain_ && domain_->version() != publishedBoundaries_) {
            const auto& program = domain_->geometry().program();
            auto write = host_.allocate({.bytes = Boundaries::Published::bytes(program),
                                         .alignment = 16,
                                         .schema = Boundaries::Published::Schema});
            Boundaries::Published::encode(Transfer::Cpu::map(write), domain_->space(), program);
            boundaries_.publish(std::move(write));
            publishedBoundaries_ = domain_->version();
        }
    }

    void run() {
        commands_.beginServing();
        auto next = std::chrono::steady_clock::now();
        while (!stop_) {
            commands_.runUntil(next, [this] { return stop_.load(); });
            if (stop_) break;
            step();
            next = std::chrono::steady_clock::now() + period_;
        }
        commands_.endServing();
    }

    void requestStop() {
        stop_ = true;
        commands_.wake();
    }

    Transfer::Source& positions() override { return positions_; }
    Transfer::Source* kinds() override { return &kinds_; }
    /// Without a domain nothing is published here.
    Transfer::Source& boundaries() override { return boundaries_; }

    [[nodiscard]] size_t steps() const noexcept { return steps_; }

    glm::vec3 cellSize{};

private:
    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host, const Domain* domain,
              std::chrono::milliseconds period)
        : atoms_(atoms), commands_(commands), host_(host), domain_(domain), period_(period) {
        publish();
    }

    AtomStorage& atoms_;
    Tasks::Queue& commands_;
    Transfer::StorageProviderAPI& host_;
    ParticleDynamics::IntegratorAPI* integrator_ = nullptr;
    const Domain* domain_ = nullptr;
    std::chrono::milliseconds period_;
    std::atomic<bool> stop_{false};
    std::atomic<size_t> steps_{0};
    Transfer::Source positions_{Transfer::uniqueDataset()};
    Transfer::Source kinds_{Transfer::uniqueDataset()};
    Transfer::Source boundaries_{Transfer::uniqueDataset()};
    std::vector<uint32_t> publishedKinds_;
    bool kindsPublished_ = false;
    uint64_t publishedBoundaries_ = 0;
};

}
