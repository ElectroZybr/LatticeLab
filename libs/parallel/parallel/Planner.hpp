#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <typeindex>
#include <vector>

#include "Heft.hpp"
#include "Program.hpp"
#include "ProgramTables.hpp"

namespace Parallel {

/// Метаданные стадии для планировщика размещения.
struct PlannerStageInfo {
    std::string name;
    std::optional<StageAccess> access;
    std::vector<Name> barrierReads;
    std::vector<Name> publishReads;
    /// Индексы устройств, на которых у этой стадии есть реализация (по возрастанию).
    std::vector<uint32_t> supportedDevices;
};

/// Наблюдение одного выполненного шага программы для адаптивного планировщика.
struct StepObservation {
    std::span<const size_t> partRows;
    size_t totalRows = 0;
    std::span<const std::string> deviceNames;
    std::span<const PlannerStageInfo> stages;
    const std::map<std::type_index, uint64_t>* fieldBufferBytes = nullptr;
    const Program* program = nullptr;
    std::span<const double> instructionTimingsUs;
    bool gpuTimingsFresh = false;
};

/// Контракт политики автоматического размещения шага поверх PlacementTable.
struct PlannerAPI {
    virtual ~PlannerAPI() = default;
    virtual void observe(const StepObservation& observation, PlacementTable& placement) = 0;
    virtual bool wantsFreshTimings() const noexcept { return false; }
    virtual void reset() = 0;
};

/// Контракт программы шага, которой может управлять внешний планировщик (например, пакет Scheduler).
class SchedulableAPI {
public:
    virtual ~SchedulableAPI() = default;

    struct Snapshot {
        uint64_t stepSequence = 0;
        std::vector<size_t> partRows;
        size_t totalRows = 0;
        std::vector<std::string> deviceNames;
        std::vector<PlannerStageInfo> stages;
        std::map<std::type_index, uint64_t> fieldBufferBytes;
        Program program;
        std::vector<double> instructionTimingsUs;
        bool gpuTimingsFresh = false;
    };

    using Observer = std::function<void(const StepObservation&, PlacementTable&)>;

    virtual bool latestSnapshot(Snapshot& out) const = 0;
    virtual void setWantFreshTimings(bool want) noexcept = 0;
    virtual void setObserver(Observer observer) = 0;
    virtual PlacementTable* placementTable() noexcept = 0;
};

/// Пассивный режим: оставляет таблицу PlacementTable целиком под ручным управлением.
class ManualPlanner final : public PlannerAPI {
public:
    void observe(const StepObservation&, PlacementTable&) override {}
    bool wantsFreshTimings() const noexcept override { return false; }
    void reset() override {}
};

/// Адаптивный планировщик HEFT поверх PlacementTable: обмеряет доступные устройства,
/// выбирает минимальный установившийся makespan среди BSP и гибридных вариантов и
/// пересобирает раскладку с гистерезисом.
class HeftPlanner final : public PlannerAPI {
public:
    uint32_t warmupSteps = 5;
    uint32_t replanInterval = 50;
    double hysteresis = 0.15;

    void setTransferCostFn(TransferCostFn fn);
    void setOnStatusChanged(std::function<void()> cb);
    void setExternalDeviceLoad(std::vector<double> externalLoadUs);

    std::string phase() const;
    double predictedUs() const;
    double lastActualUs() const;
    int64_t replans() const;
    std::vector<double> currentDeviceLoadUs() const;
    std::vector<StageCostSnapshot> costSnapshot() const;

    bool wantsFreshTimings() const noexcept override { return wantsFresh_.load(std::memory_order_acquire); }
    void observe(const StepObservation& observation, PlacementTable& placement) override;
    bool replanIfReady(const StepObservation& observation, PlacementTable& placement);
    void reset() override;

private:
    struct CandidatePlan {
        std::vector<PlacementRule> rules;
        double makespanUs = 0.0;
        std::vector<double> deviceLoadUs;
        size_t activePartCount = 1;
    };

    double evalTransferLocked(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes) const;
    double scoreCandidateLocked(const CandidatePlan& cand) const;
    CandidatePlan buildCandidateForPartsLocked(const StepObservation& obs, size_t partCount) const;
    CandidatePlan buildUniformCandidateLocked(const StepObservation& obs, uint32_t device) const;
    SteadyStateProfile evaluateRulesLocked(const StepObservation& obs, std::span<const PlacementRule> rules) const;
    bool applyPlanLocked(const StepObservation& obs, PlacementTable& placement, bool& changedStatus);
    void resetStateLocked();

    mutable std::mutex mutex_;
    CostModel costModel_;
    TransferCostFn customTransferCost_;
    std::function<void()> onStatusChanged_;
    std::vector<double> externalDeviceLoad_;
    bool forceReplan_ = false;

    std::vector<std::string> lastDevices_;
    std::vector<std::string> lastComputeStages_;
    std::vector<PlacementRule> initialRules_;
    bool initialRulesCaptured_ = false;
    std::optional<uint32_t> probingDevice_;
    uint32_t settleRemaining_ = 0;
    bool hasAppliedPlan_ = false;
    uint32_t stepsSincePlan_ = 0;

    std::string phase_ = "warmup";
    double predictedUs_ = 0.0;
    double lastActualUs_ = 0.0;
    std::vector<double> currentDeviceLoadUs_;
    int64_t replans_ = 0;
    std::atomic<bool> wantsFresh_{true};
};

} // namespace Parallel
