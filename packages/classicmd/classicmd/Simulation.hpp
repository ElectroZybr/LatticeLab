#pragma once

#include <Lattice/kernel/Revision.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

#include <async/Job.hpp>
#include <compute/ComputeAPI.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Publication.hpp>
#include <integrators/Signature.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSink.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>

#include "AtomData.hpp"
#include "Atoms.hpp"

namespace ClassicMD {

/// Владелец симуляции молекулярной динамики: управляет собственным циклом шагов (`Tasks::Loop`),
/// публикует частицы и `AtomData` через `Data::PublishedSource`, принимает частицы от генераторов
/// через `ParticleDynamics::ParticleSinkAPI` и делегирует исполнение `Function` в `Compute`.
class Simulation final : public Data::PublishedSource, public ParticleDynamics::ParticleSinkAPI {
public:
    static constexpr double DefaultRateHz = 60.0;

    Simulation(Compute::ComputeAPI& compute, Transfer::DomainAPI& hostMem, std::string programName, Atoms& atoms)
        : atoms_(atoms), hostMem_(hostMem), atomData_(hostMem),
          published_(atoms.parts(), {atoms.parts().id<Pos>(), atoms.parts().id<DataId>()}, &atomData_.table()),
          program_(compute.createProgram(std::move(programName))),
          loop_([this] { stepOnce(); }, commands_, periodFor(DefaultRateHz)) {
        writeAtomsOnOwner({}, /*resetTime=*/true);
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

    size_t particleCount() const noexcept override { return particleCount_.load(std::memory_order_acquire); }

    std::optional<uint32_t> resolveElement(std::string_view name) const override {
        return commands_.call([this, key = std::string(name)] {
            if (const auto row = atomData_.findRow(key)) return std::optional<uint32_t>{static_cast<uint32_t>(*row)};
            return std::optional<uint32_t>{};
        });
    }

    void clearParticles() override {
        commands_.call([this] { writeAtomsOnOwner({}, /*resetTime=*/true); });
    }

    void replaceParticles(ParticleDynamics::ParticleBatch batch) override {
        commands_.call([this, batch = std::move(batch)]() mutable { writeAtomsOnOwner(batch, /*resetTime=*/true); });
    }

    void setServeDomains(std::vector<Transfer::DomainAPI*> domains) noexcept { serveDomains_ = std::move(domains); }

    void appendParticles(ParticleDynamics::ParticleBatch batch) override {
        if (batch.empty()) return;
        if (particleCount_.load(std::memory_order_acquire) == 0) {
            commands_.call(
                [this, batch = std::move(batch)]() mutable { writeAtomsOnOwner(batch, /*resetTime=*/false); });
            return;
        }
        // Шаг 1 (на потоке симуляции): атомарно захватываем согласованные снимки одного шага.
        using Snap = decltype(atoms_.parts().field<Pos>(0).source().latest());
        struct PartSnapshot {
            size_t part = 0;
            size_t rows = 0;
            Snap pos, vel, id;
        };
        const auto snaps = commands_.call([this] {
            auto& table = atoms_.parts();
            std::vector<PartSnapshot> out;
            out.reserve(table.count());
            for (size_t part = 0; part < table.count(); ++part) {
                const size_t rows = atoms_.rows(part);
                if (rows == 0) continue;
                out.push_back({.part = part,
                               .rows = rows,
                               .pos = table.field<Pos>(part).source().latest(),
                               .vel = table.field<Vel>(part).source().latest(),
                               .id = table.field<DataId>(part).source().latest()});
            }
            return out;
        });
        // Шаг 2 (на потоке-владельце устройств — host): дотягиваем снимки без гонки с транспортом GPU.
        ParticleDynamics::ParticleBatch merged;
        size_t total = batch.size();
        for (const auto& s : snaps) total += s.rows;
        merged.positions.reserve(total);
        merged.velocities.reserve(total);
        merged.dataIds.reserve(total);
        auto& table = atoms_.parts();
        for (const auto& s : snaps) {
            if (!s.pos || !s.vel || !s.id)
                throw Lattice::Exception<Simulation>("cannot append particles: missing field snapshot");
            const auto posLease = readSnapshotOnHost(table.field<Pos>(s.part), *s.pos);
            const auto velLease = readSnapshotOnHost(table.field<Vel>(s.part), *s.vel);
            const auto idLease = readSnapshotOnHost(table.field<DataId>(s.part), *s.id);
            const auto pos = Data::Cpu::read<Pos>(posLease, s.rows);
            const auto vel = Data::Cpu::read<Vel>(velLease, s.rows);
            const auto ids = Data::Cpu::read<DataId>(idLease, s.rows);
            const auto [px, py, pz] = pos.columns();
            const auto [vx, vy, vz] = vel.columns();
            const auto idCol = ids.column();
            for (size_t i = 0; i < s.rows; ++i) {
                merged.positions.emplace_back(px[i], py[i], pz[i]);
                merged.velocities.emplace_back(vx[i], vy[i], vz[i]);
                merged.dataIds.push_back(idCol[i]);
            }
        }
        merged.append(batch);
        // Шаг 3 (на потоке симуляции): атомарно записываем объединённую таблицу и публикуем.
        commands_.call(
            [this, merged = std::move(merged)]() mutable { writeAtomsOnOwner(merged, /*resetTime=*/false); });
    }

    int64_t steps() const noexcept { return int64_t(loop_.steps()); }
    double simTime() const noexcept { return simTime_.load(std::memory_order_acquire); }
    bool paused = false;
    bool unlimited = false;
    double rateHz = DefaultRateHz;

    void setPaused(bool value) noexcept {
        paused = value;
        loop_.setPaused(value);
    }
    void setUnlimited(bool value) noexcept {
        unlimited = value;
        syncLoopPeriod();
    }
    void setRate(double hz) noexcept {
        rateHz = hz;
        syncLoopPeriod();
    }
    AtomData& atomData() noexcept { return atomData_; }
    const AtomData& atomData() const noexcept { return atomData_; }
    template<class F>
    auto editAtomData(F&& fn) {
        return commands_.call([this, fn = std::forward<F>(fn)]() mutable { return fn(atomData_); });
    }
    Lattice::Revision revision;

private:
    Transfer::WriteLease acquireHostWrite(Transfer::Versions& versions, std::string_view fieldName) {
        constexpr size_t kMaxAutoBuffers = 64;
        auto lease = versions.write(hostMem_);
        if (!lease) {
            auto limits = versions.limits();
            if (limits.buffers < kMaxAutoBuffers) {
                ++limits.buffers;
                versions.setLimits(limits);
                lease = versions.write(hostMem_);
            }
        }
        if (!lease) throw Lattice::Exception<Simulation>("no free buffer to write '{}'", fieldName);
        return std::move(*lease);
    }

    template<class Snapshot>
    Transfer::ReadLease readSnapshotOnHost(Transfer::Versions& versions, const Snapshot& snap) {
        if (auto local = versions.find(snap, hostMem_)) return local->read();
        auto delivery = versions.read(snap, hostMem_);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
            hostMem_.serve();
            for (auto* domain : serveDomains_) domain->serve();
        }
        delivery.completion().requireReady();
        return delivery.read();
    }

    void writeAtomsOnOwner(const ParticleDynamics::ParticleBatch& batch, bool resetTime) {
        auto& table = atoms_.parts();
        const size_t totalParts = table.count();
        size_t activeParts = 0;
        for (size_t p = 0; p < totalParts; ++p)
            if (atoms_.rows(p) > 0) activeParts = p + 1;
        activeParts = std::clamp<size_t>(activeParts, 1, totalParts);

        const size_t count = batch.positions.size();
        const size_t perPart = count == 0 ? 0 : (count + activeParts - 1) / activeParts;
        if (perPart > table.capacity()) table.relayout(std::max(perPart, table.capacity() * 2));

        const bool hasVel = batch.velocities.size() == count;
        const bool hasIds = batch.dataIds.size() == count;
        for (size_t part = 0, first = 0; part < totalParts; ++part) {
            const size_t rows = (part < activeParts) ? std::min(perPart, count - std::min(first, count)) : 0;
            const size_t partFirst = first;
            first += rows;
            atoms_.setRows(part, rows, rows);
            const auto write = [&]<class Field>(std::string_view name, auto fill) {
                auto& versions = table.field<Field>(part);
                auto lease = acquireHostWrite(versions, name);
                fill(Data::Cpu::write<Field>(lease, rows));
                versions.publish(std::move(lease));
            };
            write.template operator()<Pos>("Pos", [&](auto view) {
                for (size_t i = 0; i < rows; ++i) {
                    const glm::vec3 p = batch.positions[partFirst + i];
                    view.template column<Pos::X>()[i] = p.x;
                    view.template column<Pos::Y>()[i] = p.y;
                    view.template column<Pos::Z>()[i] = p.z;
                }
            });
            write.template operator()<Vel>("Vel", [&](auto view) {
                for (size_t i = 0; i < rows; ++i) {
                    const glm::vec3 v = hasVel ? batch.velocities[partFirst + i] : glm::vec3(0.0f);
                    view.template column<Vel::X>()[i] = v.x;
                    view.template column<Vel::Y>()[i] = v.y;
                    view.template column<Vel::Z>()[i] = v.z;
                }
            });
            write.template operator()<Force>("Force", [](auto view) {
                std::ranges::fill(view.template column<Force::X>(), 0.0f);
                std::ranges::fill(view.template column<Force::Y>(), 0.0f);
                std::ranges::fill(view.template column<Force::Z>(), 0.0f);
            });
            write.template operator()<InvMass>("InvMass", [](auto view) { std::ranges::fill(view.column(), 1.0f); });
            write.template operator()<DataId>("DataId", [&](auto view) {
                for (size_t i = 0; i < rows; ++i) view.column()[i] = hasIds ? batch.dataIds[partFirst + i] : 0u;
            });
        }
        published_.publish();
        particleCount_.store(count, std::memory_order_release);
        if (resetTime) simTime_.store(0.0, std::memory_order_release);
        revision.bump();
    }

    void stepOnce() {
        if (!hasProgram_.load(std::memory_order_acquire)) return;
        const auto* integ = integrator_.load(std::memory_order_acquire);
        const double dt = integ ? double(integ->dt()) : 0.0;
        program_.step();
        simTime_.store(simTime_.load(std::memory_order_relaxed) + dt, std::memory_order_release);
        revision.bump();
    }

    static std::chrono::nanoseconds periodFor(double hz) noexcept {
        return hz > 0.0 ? std::chrono::nanoseconds(static_cast<int64_t>(std::llround(1e9 / hz)))
                        : std::chrono::nanoseconds::zero();
    }

    void syncLoopPeriod() noexcept {
        loop_.setPeriod(unlimited ? std::chrono::nanoseconds::zero() : periodFor(rateHz));
    }

    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    Atoms& atoms_;
    Transfer::DomainAPI& hostMem_;
    std::vector<Transfer::DomainAPI*> serveDomains_;
    AtomData atomData_;
    Data::Publication published_;
    mutable Tasks::Queue commands_;
    Compute::ProgramHandle program_;
    Tasks::Loop loop_;
    std::atomic<bool> hasProgram_{false};
    std::atomic<size_t> particleCount_{0};
    std::atomic<const ParticleDynamics::IntegratorAPI*> integrator_{nullptr};
    std::atomic<double> simTime_{0.0};
    Async::Job lastJob_;
    ParticleDynamics::IntegratorAPI* configuredIntegrator_ = nullptr;
    Data::Table* configuredAtoms_ = nullptr;
    std::vector<Compute::FunctionSourceAPI*> configuredSources_;
};

} // namespace ClassicMD
