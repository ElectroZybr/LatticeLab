#pragma once

#include <Lattice/kernel/Revision.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include <async/Job.hpp>
#include <compute/ComputeAPI.hpp>
#include <data/Publication.hpp>
#include <integrators/Signature.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>

#include "AtomData.hpp"
#include "Atoms.hpp"

namespace ClassicMD {

/// Владелец симуляции молекулярной динамики: управляет собственным циклом шагов (`Tasks::Loop`),
/// публикует частицы и `AtomData` через `Data::PublishedSource` и делегирует исполнение `Function` в `Compute`.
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

    void configure(ParticleDynamics::IntegratorAPI* integrator, Data::Table* atomsTable,
                   std::vector<Compute::FunctionSourceAPI*> sources) {
        configuredIntegrator_ = integrator;
        configuredAtoms_ = atomsTable;
        configuredSources_ = std::move(sources);
        rebuildProgram();
    }

    void rebuildProgram() {
        if (!configuredIntegrator_ || !configuredAtoms_) {
            clearProgram();
            return;
        }
        Compute::Function body;
        for (auto* contribution : configuredSources_) body.add(contribution->function());
        Compute::Function step;
        step.whenChanged(Compute::fn<Integrators::SyncInvMass>("sync_mass"));
        step.add(configuredIntegrator_->buildStep(body));
        step.bind(atomData_.table());
        setProgram(std::move(step), configuredIntegrator_, *configuredAtoms_);
    }

    void setProgram(Compute::Function fn, const ParticleDynamics::IntegratorAPI* integrator, Data::Table& atomsTable) {
        fn.bind(atomsTable, Compute::PartitionPolicy::Rebalance).publish(published_);
        commands_.call([this, fn = std::move(fn), integrator]() mutable {
            integrator_.store(integrator, std::memory_order_release);
            program_.update(std::move(fn));
            hasProgram_.store(true, std::memory_order_release);
        });
    }

    void clearProgram() {
        configuredIntegrator_ = nullptr;
        configuredAtoms_ = nullptr;
        configuredSources_.clear();
        commands_.call([this] {
            hasProgram_.store(false, std::memory_order_release);
            integrator_.store(nullptr, std::memory_order_release);
            program_.update(Compute::Function{});
        });
    }

    void run() { loop_.run(); }
    void requestStop() { loop_.requestStop(); }

    void close() {
        configuredIntegrator_ = nullptr;
        configuredAtoms_ = nullptr;
        configuredSources_.clear();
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
    template<class F>
    auto editAtomData(F&& fn) {
        return commands_.call([this, fn = std::forward<F>(fn)]() mutable { return fn(atomData_); });
    }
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
    ParticleDynamics::IntegratorAPI* configuredIntegrator_ = nullptr;
    Data::Table* configuredAtoms_ = nullptr;
    std::vector<Compute::FunctionSourceAPI*> configuredSources_;
};

} // namespace ClassicMD
