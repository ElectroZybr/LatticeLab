#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <topology/Graph.hpp>
#include <vector>

#include <compute/ComputeAPI.hpp>
#include <compute/Runtime.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Queue.hpp>

#include "Policy.hpp"
#include "SnapshotPublisher.hpp"

namespace Compute {

/// Единый сервис-владелец `Compute::Runtime` на процесс:
/// каталог реализаций ядер, синхронизация устройств из `Nodes`, исполнение программ, политика размещения и таблицы.
class Manager final : public ComputeAPI {
public:
    struct CpuDeviceRef {
        std::string name;
        Machine::CpuDevice* device = nullptr;
    };
    struct GpuDeviceRef {
        std::string name;
        Machine::GpuDevice* device = nullptr;
    };

    Manager() = default;
    ~Manager() override { close(); }
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    // ComputeAPI
    void registerImpl(std::string opKey, ImplEntry entry) override;
    ProgramHandle createProgram(std::string name, Function fn = Function{}) override;

    // Сервис и жизненный цикл (host / Lattice)
    void run();
    void requestStop();
    void configure(std::vector<CpuDeviceRef> cpus, std::vector<GpuDeviceRef> gpus, PolicyAPI* policy,
                   const Topology::TopologyAPI* topology);
    void detachPolicy(PolicyAPI* policy);
    std::weak_ptr<int> aliveToken() const noexcept { return alive_; }
    void maintain();
    void close();

    // Host-side доступ к последнему опубликованному снимку таблиц (0 мьютексов)
    bool timings = false;
    void setTimings(bool enabled);
    const std::string& defaultDevice() const noexcept { return snapshots_.current().defaultDevice; }
    std::vector<std::string> deviceChoices() const;
    void setDefaultDevice(std::string device);
    void setProgramParts(std::string_view nodeName, int64_t parts);
    void setProgramFunctionDevice(std::string_view nodeName, size_t row, std::string device);
    void setProgramTriggerDevice(std::string_view nodeName, size_t row, std::string device);
    const TableSnapshot& tables() const noexcept { return snapshots_.current(); }
    const ProgramViewSnapshot* program(std::string_view nodeName) const noexcept {
        return snapshots_.findProgram(nodeName);
    }
    size_t programCount() const noexcept { return snapshots_.current().programCount; }
    Lattice::Revision& programsRevision() noexcept { return snapshots_.programsRevision; }
    Lattice::Revision& defaultDeviceRevision() noexcept { return snapshots_.defaultDeviceRevision; }

private:
    struct ProgramSlot {
        std::string name;
        Function fn;
        Compute::Compiled compiled;
        bool dirtyFn = true;
    };
    class ProgramControl;

    ProgramSlot* findSlotByNodeName(std::string_view nodeName);
    void mutatePlacementOnOwner(const std::function<void()>& mutate, ProgramSlot* onlySlot = nullptr);
    void updateProgram(uint64_t id, Function fn);
    void stepProgram(uint64_t id);
    void removeProgram(uint64_t id);
    void syncDevicesOnOwner(const std::vector<CpuDeviceRef>& cpus, const std::vector<GpuDeviceRef>& gpus);
    void tickPolicyAndPublish();

    Tasks::Queue commands_;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
    std::atomic<bool> stop_{false};
    std::atomic<bool> timings_{false};
    std::atomic<uint64_t> nextProgramId_{1};
    SnapshotPublisher snapshots_;

    // Только поток-владелец `Compute` (никаких мьютексов)
    Compute::Runtime runtime_;
    std::map<uint64_t, ProgramSlot> slots_;
    ManualPolicy fallbackPolicy_;
    PolicyAPI* policy_ = nullptr;
    TransferCostFn transferCost_;
    bool hasTopology_ = false;
    std::map<std::string, Machine::CpuDevice*> syncedCpus_;
    std::map<std::string, Machine::GpuDevice*> syncedGpus_;
};

} // namespace Compute
