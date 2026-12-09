#pragma once

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <data/Table.hpp>
#include <parallel/Program.hpp>
#include <parallel/ProgramTables.hpp>
#include <parallelcpu/Kernel.hpp>
#include <tasks/Team.hpp>
#include <transfer/BufferPool.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Timer.hpp>

#include "Kernel.hpp"

namespace Parallel::Hybrid {

/// Стадия гибридной программы шага: модель и ядра (CPU / WGPU) или непрозрачная стадия-барьер.
struct Stage {
    std::string name;
    StageModelAPI* model = nullptr;
    Cpu::KernelAPI* cpu = nullptr;
    Wgpu::KernelAPI* gpu = nullptr;
    Lattice::PipelineAPI* opaque = nullptr;
    /// Поля, которые непрозрачная стадия-барьер требует в памяти cpu0 (публикуются через Copy перед барьером).
    std::vector<Name> barrierReads;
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
class Program final : public Lattice::PipelineAPI {
public:
    Program(Data::Table& table, Transfer::DomainAPI& cpuMemory, const Tasks::Team& team,
            std::optional<GpuTarget> gpu = std::nullopt, const PlacementTable* placement = nullptr,
            ProgramTable* programTable = nullptr);

    ~Program() override;

    void setStages(std::vector<Stage> stages);
    void run() override;
    void cancel();
    void close();

    const ::Parallel::Program& program() const noexcept { return program_; }
    std::vector<std::string> deviceNames() const;

private:
    using CopyPoolKey = std::tuple<uint32_t, std::type_index, uint32_t>;

    DomainMap collectInitialDomains();
    void rebuildLocked(const DomainMap& initialDomains, uint64_t placementVersion);
    Transfer::WriteLease acquireCopyBuffer(uint32_t device, std::type_index field, uint32_t part,
                                           Transfer::Layout layout);
    void ensureGpuHeader(std::type_index fieldType, uint32_t part, Transfer::WriteLease& gpuWrite);

    Data::Table& table_;
    Transfer::DomainAPI& cpuMemory_;
    const Tasks::Team& team_;
    std::optional<GpuTarget> gpu_;
    const PlacementTable* placement_ = nullptr;
    ProgramTable* programTable_ = nullptr;

    std::mutex mutex_;
    std::vector<Stage> stages_;
    std::vector<std::string> stageNames_;
    bool stale_ = true;
    uint64_t builtPlacementVersion_ = 0;
    DomainMap builtInitialDomains_;
    ::Parallel::Program program_;
    std::vector<std::vector<uint32_t>> dependents_;
    std::vector<bool> feedsGpu_;
    std::map<CopyPoolKey, std::unique_ptr<Transfer::BufferPool>> copyPools_;
    std::unique_ptr<::Wgpu::Timer> gpuTimer_;
    std::unordered_map<WGPUBuffer, std::pair<uint64_t, size_t>> gpuHeaderCache_;
    std::vector<double> lastMeasuredTimingsUs_;
    std::chrono::steady_clock::time_point lastGpuMeasureAt_{};
    bool hasGpuTimings_ = false;
    std::atomic<bool> cancelled_{false};
};

} // namespace Parallel::Hybrid
