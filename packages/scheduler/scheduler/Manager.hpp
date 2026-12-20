#pragma once

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Revision.hpp>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <parallel/Planner.hpp>
#include <string>
#include <topology/Graph.hpp>
#include <vector>

#include "Tables.hpp"

namespace Scheduler {

/// Контракт политики слота `Scheduler/policy` (`Manual` | `HEFT`).
struct PolicyAPI {
    enum class Mode : uint8_t { Manual, Heft };

    virtual ~PolicyAPI() = default;
    virtual Mode mode() const noexcept = 0;
};

class ManualPolicy final : public PolicyAPI {
public:
    Mode mode() const noexcept override { return Mode::Manual; }
};

class HeftPolicy final : public PolicyAPI {
public:
    uint32_t warmupSteps = 5;
    uint32_t replanInterval = 50;
    double hysteresis = 0.15;

    Mode mode() const noexcept override { return Mode::Heft; }
    void reprofile() noexcept { reprofileEpoch_.fetch_add(1, std::memory_order_release); }
    uint64_t reprofileEpoch() const noexcept { return reprofileEpoch_.load(std::memory_order_acquire); }

private:
    std::atomic<uint64_t> reprofileEpoch_{0};
};

/// Глобальный координатор размещения всех `Parallel::SchedulableAPI` программ в дереве рантайма:
/// берёт карту стоимости переносов из `Topology::TopologyAPI`, собирает замеры с каждой программы
/// и балансирует нагрузку устройств между активными программами.
class Manager final {
public:
    struct ProgramRef {
        Lattice::NodeId id = Lattice::InvalidNodeId;
        std::string path;
        Parallel::SchedulableAPI* program = nullptr;
    };

    Manager() noexcept = default;
    Manager(ProgramsTable& programsTable, ModelTable& modelTable) noexcept
        : programsTable_(&programsTable), modelTable_(&modelTable) {}

    ProgramsTable& programsTable() noexcept { return *programsTable_; }
    ModelTable& modelTable() noexcept { return *modelTable_; }

    std::unique_lock<std::mutex> programsLock() const { return programsTable_->lock(); }
    const std::vector<ProgramRow>& programsEntriesUnlocked() const noexcept {
        return programsTable_->entriesUnlocked();
    }
    uint64_t programsStampUnlocked() const noexcept { return programsTable_->stampUnlocked(); }

    std::unique_lock<std::mutex> modelLock() const { return modelTable_->lock(); }
    const std::vector<ModelRow>& modelEntriesUnlocked() const noexcept { return modelTable_->entriesUnlocked(); }
    uint64_t modelStampUnlocked() const noexcept { return modelTable_->stampUnlocked(); }

    void setPrograms(std::vector<ProgramRef> programs);
    void setTopology(const Topology::TopologyAPI* topology) noexcept { topology_ = topology; }
    void setPolicy(PolicyAPI* policy) noexcept { policy_ = policy; }

    Lattice::Revision programsRevision;
    size_t programCount() const noexcept { return programCount_.load(std::memory_order_acquire); }

    void maintain();
    void close();

private:
    struct ProgramEntry {
        std::string path;
        std::shared_ptr<Parallel::HeftPlanner> planner;
        bool observerAttached = false;
        uint64_t reprofileEpochSeen = 0;
        Parallel::SchedulableAPI::Snapshot lastSnapshot;
        bool hasSnapshot = false;
        std::vector<std::string> topologyDeviceKey;
        Parallel::TransferCostFn topologyFn;
        std::vector<double> lastExternalLoad;
    };

    ProgramsTable ownedProgramsTable_;
    ModelTable ownedModelTable_;
    ProgramsTable* programsTable_ = &ownedProgramsTable_;
    ModelTable* modelTable_ = &ownedModelTable_;
    std::vector<ProgramRef> programs_;
    const Topology::TopologyAPI* topology_ = nullptr;
    PolicyAPI* policy_ = nullptr;
    std::atomic<size_t> programCount_{0};
    PolicyAPI::Mode lastMode_ = PolicyAPI::Mode::Manual;
    std::map<Lattice::NodeId, ProgramEntry> entries_;
};

} // namespace Scheduler
