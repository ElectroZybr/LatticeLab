#pragma once

#include <atomic>
#include <chrono>

#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSystemAPI.hpp>
#include <glm/vec3.hpp>

#include "Domain.hpp"

namespace ClassicMD {

/// Classical MD simulation. A step is its integrator's step: the scheme runs the step
/// pipeline (boundaries, forces) between its halves. The integrator is assigned, not owned
/// (setIntegrator): replacing it leaves the simulation running; without one a step does
/// nothing. run() steps with a fixed period until requestStop(); composition decides
/// whether it runs as a service.
///
/// The thread running run() owns the state. Everything else changes it through the
/// command queue it serves: extra steps, parameters, copies for rendering run between
/// steps. Without run() commands execute at once on their callers, one at a time.
class ClassicMD final : public ParticleDynamics::ParticleSystemAPI {
public:
    ClassicMD(ParticleDynamics::ParticleStorage& atoms, Tasks::Queue& commands,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : atoms_(atoms), commands_(commands), period_(period) {}

    ClassicMD(ParticleDynamics::ParticleStorage& atoms, Tasks::Queue& commands, const Domain& domain,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : atoms_(atoms), commands_(commands), domain_(&domain), period_(period) {}

    /// Use `integrator` from the next step; returns once the current step is over, so the
    /// old one may go right after.
    void setIntegrator(ParticleDynamics::IntegratorAPI* integrator) {
        commands_.call([&] { integrator_ = integrator; });
    }

    ParticleDynamics::IntegratorAPI* integrator() const noexcept { return integrator_; }

    /// One step, on the owner thread (from run() or a command).
    void step() {
        if (!integrator_)
            return;
        integrator_->step();
        ++steps_;
    }

    void run() {
        commands_.beginServing();
        auto next = std::chrono::steady_clock::now();
        while (!stop_) {
            commands_.runUntil(next, [this] { return stop_.load(); });
            if (stop_)
                break;
            step();
            next = std::chrono::steady_clock::now() + period_;
        }
        commands_.endServing();
    }

    void requestStop() {
        stop_ = true;
        commands_.wake();
    }

    const ParticleDynamics::ParticleStorage& particles() const override { return atoms_; }
    ParticleDynamics::BoundaryView boundaries() const override {
        return domain_ ? ParticleDynamics::BoundaryView{.space = &domain_->space(),
                                                         .program = &domain_->geometry().program(),
                                                         .version = domain_->version()}
                       : ParticleDynamics::BoundaryView{};
    }
    Tasks::Queue& commands() override { return commands_; }

    [[nodiscard]] size_t steps() const noexcept { return steps_; }

    glm::vec3 cellSize{};

private:
    ParticleDynamics::ParticleStorage& atoms_;
    Tasks::Queue& commands_;
    ParticleDynamics::IntegratorAPI* integrator_ = nullptr;
    const Domain* domain_ = nullptr;
    std::chrono::milliseconds period_;
    std::atomic<bool> stop_{false};
    std::atomic<size_t> steps_{0};
};

}
