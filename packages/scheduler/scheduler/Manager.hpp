#pragma once

#include <Lattice/kernel/NodeSystem.hpp>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <parallel/Planner.hpp>
#include <string>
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
    Manager(ProgramsTable& programsTable, ModelTable& modelTable)
        : programsTable_(programsTable), modelTable_(modelTable) {}

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId owner);
    void setOnProgramsCountChanged(std::function<void()> cb);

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

    ProgramsTable& programsTable_;
    ModelTable& modelTable_;
    Lattice::NodeSystem* nodes_ = nullptr;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Lattice::NodeId owner_ = Lattice::InvalidNodeId;
    std::function<void()> onProgramsCountChanged_;
    std::atomic<size_t> programCount_{0};
    PolicyAPI::Mode lastMode_ = PolicyAPI::Mode::Manual;
    std::map<Lattice::NodeId, ProgramEntry> entries_;
};

} // namespace Scheduler
