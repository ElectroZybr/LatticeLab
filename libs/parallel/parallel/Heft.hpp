#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <utility>
#include <vector>

#include "Program.hpp"
#include "ProgramTables.hpp"

namespace Parallel {

/// Оценка стоимости переноса (в мкс) между доменами устройств для буфера заданного размера.
using TransferCostFn = std::function<double(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes)>;

struct StageCostSnapshot {
    std::string stage;
    uint32_t device = 0;
    size_t rows = 0;
    double medianUs = 0.0;
    size_t samples = 0;
};

/// Скользящая модель стоимости стадий и междоменных копий на базе реальных замеров.
class CostModel {
public:
    static constexpr size_t WindowSize = 16;
    static constexpr double DefaultCopyLatencyUs = 10.0;
    static constexpr double DefaultCopyBytesPerUs = 10000.0; // 10 ГБ/с (PCIe)
    static constexpr double CpuFloorUs = 0.5;
    static constexpr double GpuFloorUs = 5.0;

    void clear();
    void setTotalRows(size_t totalRows);
    size_t totalRows() const noexcept { return totalRows_; }

    void recordStage(std::string_view stage, uint32_t device, size_t partRows, double us);
    size_t sampleCount(std::string_view stage, uint32_t device) const;
    std::optional<double> estimateStageUs(std::string_view stage, uint32_t device, size_t targetPartRows) const;

    void recordCopy(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes, double us);
    double estimateTransferUs(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes) const;
    std::vector<StageCostSnapshot> snapshot() const;

private:
    struct StageSample {
        size_t rows = 0;
        double us = 0.0;
    };
    struct CopySample {
        uint64_t bytes = 0;
        double us = 0.0;
    };

    size_t totalRows_ = 0;
    std::map<std::pair<std::string, uint32_t>, std::deque<StageSample>> stageSamples_;
    std::map<std::pair<uint32_t, uint32_t>, std::deque<CopySample>> copySamples_;
};

/// Узел DAG-графа для планировщика HEFT: вычисление `stage × part` и его оценки по устройствам.
struct HeftTask {
    uint32_t stage = 0;
    uint32_t part = 0;
    std::string stageName;
    /// Длительность в мкс для каждого устройства; +inf означает, что устройство не поддерживается.
    std::vector<double> execUs;
};

/// Ребро зависимости между задачами графа с объёмом передаваемого поля.
struct HeftEdge {
    uint32_t from = 0;
    uint32_t to = 0;
    uint64_t bytes = 0;
};

/// Постановка задачи планирования HEFT для одного DAG.
struct HeftInput {
    std::vector<HeftTask> tasks;
    std::vector<HeftEdge> edges;
    uint32_t deviceCount = 1;
    /// Опциональный штраф (мкс) на довоз StepStart-входов задачи t при запуске на устройстве d.
    std::vector<std::vector<double>> startTransferUs;
    TransferCostFn transferUs;
};

struct HeftScheduleEntry {
    uint32_t task = 0;
    uint32_t device = 0;
    double startUs = 0.0;
    double finishUs = 0.0;
};

struct HeftResult {
    std::vector<uint32_t> deviceOf;
    std::vector<HeftScheduleEntry> schedule;
    double makespanUs = 0.0;
};

/// Алгоритм HEFT (Topcuoglu et al., 2002): upward rank и insertion-based EFT с учётом стоимости переносов.
HeftResult planHeft(const HeftInput& input);

struct SteadyStateProfile {
    double makespanUs = 0.0;
    std::vector<double> deviceLoadUs;
};

/// Оценивает установившийся makespan шага и суммарную нагрузку каждого устройства (в мкс) поверх
/// реального графа Parallel::build с кэшем read-only полей и доменом последнего писателя.
SteadyStateProfile
evaluateSteadyStateProfile(std::span<const StageBuildSpec> specs, size_t parts,
                           const std::vector<uint32_t>& activeParts, uint32_t deviceCount,
                           const std::function<double(uint32_t stage, uint32_t part, uint32_t device)>& stageCostUs,
                           const std::map<std::type_index, uint64_t>& fieldBytes, const TransferCostFn& transferUs);

/// Оценивает установившийся makespan шага (в мкс).
double
evaluateSteadyStateMakespan(std::span<const StageBuildSpec> specs, size_t parts,
                            const std::vector<uint32_t>& activeParts, uint32_t deviceCount,
                            const std::function<double(uint32_t stage, uint32_t part, uint32_t device)>& stageCostUs,
                            const std::map<std::type_index, uint64_t>& fieldBytes, const TransferCostFn& transferUs);

/// Сворачивает матрицу назначений `stage × part -> device` в компактный набор правил PlacementTable.
std::vector<PlacementRule> rulesFromAssignment(std::span<const std::string> stageNames,
                                               std::span<const std::vector<uint32_t>> partDevices,
                                               const std::vector<uint32_t>& activeParts,
                                               std::span<const std::string> deviceNames);

} // namespace Parallel
