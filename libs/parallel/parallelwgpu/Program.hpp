#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <data/Table.hpp>
#include <parallel/Planner.hpp>
#include <parallel/Program.hpp>
#include <parallel/ProgramTables.hpp>
#include <parallelcpu/Kernel.hpp>
#include <tasks/Team.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Timer.hpp>

#include "Kernel.hpp"

namespace Parallel::Hybrid {

/// Стадия гибридной программы шага: модель и ядра (CPU / WGPU) или непрозрачная стадия-барьер / публикация.
struct Stage {
    std::string name;
    StageModelAPI* model = nullptr;
    Cpu::KernelAPI* cpu = nullptr;
    Wgpu::KernelAPI* gpu = nullptr;
    Lattice::PipelineAPI* opaque = nullptr;
    /// Поля, которые непрозрачная стадия-барьер требует в памяти cpu0 (публикуются через Copy перед барьером).
    std::vector<Name> barrierReads;
    /// Поля, которые точка публикации читает напрямую в их текущем домене (без Copy и глобального барьера).
    std::vector<Name> publishReads;
};

/// Целевое GPU-устройство и его домен памяти.
/// Все вызовы Wgpu::Device (ImplicitDeviceSynchronization), BufferPool и CommandList
/// безопасны напрямую из потока-исполнителя шага.
struct GpuTarget {
    ::Wgpu::Device& device;
    Transfer::DomainAPI& memory;
};

/// Гибридный исполнитель программы шага (CPU + WGPU): строит DAG с дедуплицированными Copy по таблице
/// размещения и текущим доменам версий, группирует подряд идущие GPU-стадии в общий CommandList и
/// публикует трассу программы и тайминги в ProgramTable.
class Program final : public Lattice::PipelineAPI, public Parallel::SchedulableAPI {
public:
    Program(Data::Table& table, Transfer::DomainAPI& cpuMemory, const Tasks::Team& team,
            std::optional<GpuTarget> gpu = std::nullopt, PlacementTable* placement = nullptr,
            ProgramTable* programTable = nullptr);

    ~Program() override;

    using Rebalancer = std::function<void(std::span<const PlacementRule>, std::span<const std::string>)>;

    void setStages(std::vector<Stage> stages);
    void setRebalancer(Rebalancer rebalancer);
    void setPlanner(PlannerAPI* planner);
    void run() override;
    void cancel();
    void close();

    bool latestSnapshot(SchedulableAPI::Snapshot& out) const override;
    void setWantFreshTimings(bool want) noexcept override;
    void setObserver(SchedulableAPI::Observer observer) override;
    PlacementTable* placementTable() noexcept override { return placement_; }

    const ::Parallel::Program& program() const noexcept { return program_; }
    std::vector<std::string> deviceNames() const;

private:
    void computeStageNamesLocked();
    BuildContext collectBuildContext();
    void rebuildLocked(const BuildContext& context, uint64_t placementVersion);
    void ensureGpuHeader(std::type_index fieldType, uint32_t part, Transfer::WriteLease& gpuWrite);

    Data::Table& table_;
    Transfer::DomainAPI& cpuMemory_;
    const Tasks::Team& team_;
    std::optional<GpuTarget> gpu_;
    PlacementTable* placement_ = nullptr;
    ProgramTable* programTable_ = nullptr;
    Rebalancer rebalancer_;
    PlannerAPI* planner_ = nullptr;

    std::mutex mutex_;
    std::vector<Stage> stages_;
    std::vector<std::string> stageNames_;
    std::vector<PlannerStageInfo> plannerStages_;
    std::map<std::type_index, uint64_t> fieldBufferBytes_;
    bool stale_ = true;
    uint64_t builtPlacementVersion_ = 0;
    BuildContext builtContext_;
    ::Parallel::Program program_;
    std::vector<std::vector<uint32_t>> dependents_;
    std::vector<bool> feedsGpu_;
    std::unique_ptr<::Wgpu::Timer> gpuTimer_;
    std::unordered_map<WGPUBuffer, std::pair<uint64_t, size_t>> gpuHeaderCache_;
    std::vector<double> lastMeasuredTimingsUs_;
    std::vector<uint8_t> hasMeasuredTiming_;
    std::chrono::steady_clock::time_point lastGpuMeasureAt_{};
    bool hasGpuTimings_ = false;
    std::atomic<bool> cancelled_{false};

    mutable std::mutex snapshotMutex_;
    SchedulableAPI::Snapshot latestSnapshot_;
    uint64_t stepSequence_ = 0;
    bool hasSnapshot_ = false;
    mutable std::mutex observerMutex_;
    SchedulableAPI::Observer observer_;
    std::atomic<bool> externalWantFresh_{false};
};

} // namespace Parallel::Hybrid
