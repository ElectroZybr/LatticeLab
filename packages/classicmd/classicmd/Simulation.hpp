#pragma once

#include <Lattice/kernel/Revision.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include <async/Job.hpp>
#include <compute/ComputeAPI.hpp>
#include <data/Publication.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>

#include "AtomData.hpp"
#include "Atoms.hpp"

namespace ClassicMD {

/// Владелец симуляции молекулярной динамики: управляет собственным циклом шагов (`Tasks::Loop`),
/// публикует частицы и `AtomData` через `Data::PublishedSource` и делегирует исполнение `Flow` в `Compute`.
class Simulation final : public Data::PublishedSource {
public:
    Simulation(Compute::ComputeAPI& compute, Transfer::DomainAPI& hostMem, std::string programName, Atoms& atoms,
               std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : atomData_(hostMem),
          published_(atoms.parts(), {atoms.parts().id<Pos>(), atoms.parts().id<DataId>()}, &atomData_.table()),
          program_(compute.createProgram(std::move(programName))), loop_([this] { stepOnce(); }, commands_, period) {
        published_.publish();
    }

    ~Simulation() override { close(); }
    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;

    void setProgram(Compute::Flow flow, const ParticleDynamics::IntegratorAPI* integrator, Data::Table& atomsTable) {
        flow.bind(atomsTable, Compute::PartitionPolicy::Rebalance).publish(published_);
        commands_.call([this, flow = std::move(flow), integrator]() mutable {
            integrator_.store(integrator, std::memory_order_release);
            program_.update(std::move(flow));
            hasProgram_.store(true, std::memory_order_release);
        });
    }

    void clearProgram() {
        commands_.call([this] {
            hasProgram_.store(false, std::memory_order_release);
            integrator_.store(nullptr, std::memory_order_release);
            program_.update(Compute::Flow{});
        });
    }

    void run() { loop_.run(); }
    void requestStop() { loop_.requestStop(); }

    void close() {
        loop_.requestStop();
        commands_.call([this] {
            hasProgram_.store(false, std::memory_order_release);
            integrator_.store(nullptr, std::memory_order_release);
            program_.close();
            published_.close();
            atomData_.table().close();
        });
    }

    bool idle() const noexcept { return published_.idle() && atomData_.table().idle(); }
    std::weak_ptr<int> aliveToken() const noexcept { return alive_; }

    const Async::Job& runSteps(uint64_t count) {
        lastJob_ = commands_.call([this, count] { return loop_.runSteps(count); });
        return lastJob_;
    }

    Data::Publication& publication() override { return published_; }
    Data::Table* lookup() override { return &atomData_.table(); }

    int64_t steps() const noexcept { return int64_t(loop_.steps()); }
    double simTime() const noexcept { return simTime_.load(std::memory_order_acquire); }
    AtomData& atomData() noexcept { return atomData_; }
    const AtomData& atomData() const noexcept { return atomData_; }
    Lattice::Revision revision;

private:
    void stepOnce() {
        if (!hasProgram_.load(std::memory_order_acquire)) return;
        const auto* integ = integrator_.load(std::memory_order_acquire);
        const double dt = integ ? double(integ->dt()) : 0.0;
        program_.step();
        simTime_.store(simTime_.load(std::memory_order_relaxed) + dt, std::memory_order_release);
        revision.bump();
    }

    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    AtomData atomData_;
    Data::Publication published_;
    Tasks::Queue commands_;
    Compute::ProgramHandle program_;
    Tasks::Loop loop_;
    std::atomic<bool> hasProgram_{false};
    std::atomic<const ParticleDynamics::IntegratorAPI*> integrator_{nullptr};
    std::atomic<double> simTime_{0.0};
    Async::Job lastJob_;
};

} // namespace ClassicMD
