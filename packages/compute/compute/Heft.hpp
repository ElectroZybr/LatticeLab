#pragma once

#include <compute/Placement.hpp>
#include <compute/Runtime.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Compute {

/// Оценка стоимости переноса (мкс) между устройствами для буфера заданного размера.
using TransferCostFn = std::function<double(std::string_view fromDevice, std::string_view toDevice, uint64_t bytes)>;

struct StageCostSnapshot {
    std::string stage;
    std::string device;
    size_t rows = 0;
    double medianUs = 0.0;
    size_t samples = 0;
};

struct ScheduledSpan {
    double startUs = 0.0;
    double endUs = 0.0;
    bool operator==(const ScheduledSpan&) const = default;
};

struct ProgramSchedule {
    std::vector<ScheduledSpan> spans;
    double makespanUs = 0.0;
    bool operator==(const ProgramSchedule&) const = default;
};

/// Скользящая модель стоимости стадий по замерам `Compute::Runtime`.
class CostModel {
public:
    static constexpr size_t WindowSize = 16;
    static constexpr double DefaultCopyLatencyUs = 10.0;
    static constexpr double DefaultCopyBytesPerUs = 10000.0; // 10 ГБ/с (PCIe)
    static constexpr double CpuFloorUs = 0.5;
    static constexpr double GpuFloorUs = 5.0;

    void clear();
    void setTotalRows(size_t totalRows);
    void recordStage(std::string_view stage, std::string_view device, size_t partRows, double us);
    size_t sampleCount(std::string_view stage, std::string_view device) const;
    std::optional<double> estimateStageUs(std::string_view stage, std::string_view device, size_t targetRows) const;
    std::vector<StageCostSnapshot> snapshot() const;

private:
    struct Sample {
        size_t rows = 0;
        double us = 0.0;
    };

    size_t totalRows_ = 0;
    std::map<std::pair<std::string, std::string>, std::deque<Sample>> samples_;
};

/// Рассчитывает плановые диапазоны [start_us, end_us] операций программы (run + copy)
/// по медианной модели стоимости и оценке пересылок без дрожания от единичных замеров.
ProgramSchedule scheduleProgram(const ProgramSnapshot& prog, const CostModel& model,
                                const TransferCostFn& transferCost = {});

/// Адаптивное состояние HEFT для одной программы в `Compute::Runtime`.
class HeftProgramState {
public:
    uint32_t warmupSteps = 5;
    uint32_t replanInterval = 50;
    double hysteresis = 0.15;

    void setTransferCostFn(TransferCostFn fn) { transferCost_ = std::move(fn); }
    void setExternalLoad(const std::map<std::string, double>& loadUs);
    void reset();

    bool wantsFreshTimings() const noexcept { return wantsFresh_; }
    const std::string& phase() const noexcept { return phase_; }
    double predictedUs() const noexcept { return predictedUs_; }
    double lastActualUs() const noexcept { return lastActualUs_; }
    int64_t replans() const noexcept { return replans_; }
    const std::map<std::string, double>& deviceLoadUs() const noexcept { return deviceLoadUs_; }
    std::vector<StageCostSnapshot> costSnapshot() const { return costModel_.snapshot(); }
    ProgramSchedule schedule(const ProgramSnapshot& prog) const {
        return scheduleProgram(prog, costModel_, transferCost_);
    }

    void observe(const ProgramSnapshot& prog, std::span<const std::string> devices, Placement& placement);
    void replanIfReady(const ProgramSnapshot& prog, std::span<const std::string> devices, Placement& placement);

private:
    struct Candidate {
        std::string baseDevice;
        std::map<std::pair<std::string, size_t>, std::string> opDevices;
        double makespanUs = 0.0;
        double scoreUs = 0.0;
        std::map<std::string, double> deviceLoadUs;
    };

    double evalTransfer(std::string_view fromDev, std::string_view toDev, uint64_t bytes) const;
    double stageEstimate(std::string_view stage, std::string_view device, size_t rows) const;
    Candidate evaluateSchedule(const ProgramSnapshot& prog,
                               const std::function<std::string(std::string_view stage, size_t part,
                                                               std::string_view fallback)>& resolveDev) const;
    Candidate evaluateHeft(const ProgramSnapshot& prog, std::span<const std::string> devices) const;
    Candidate evaluateUniform(const ProgramSnapshot& prog, std::string_view device) const;
    Candidate evaluateCurrent(const ProgramSnapshot& prog, const Placement& placement) const;
    void applyPlan(const ProgramSnapshot& prog, std::span<const std::string> devices, Placement& placement);

    CostModel costModel_;
    TransferCostFn transferCost_;
    std::map<std::string, double> externalLoadUs_;
    std::map<std::string, double> deviceLoadUs_;
    bool forceReplan_ = false;
    bool hasAppliedPlan_ = false;
    bool wantsFresh_ = true;

    std::vector<std::string> lastDevices_;
    uint64_t lastStepCount_ = 0;
    std::optional<size_t> probingIndex_;
    bool skipNextSample_ = false;
    uint32_t probeSamples_ = 0;
    uint32_t stepsSincePlan_ = 0;

    std::string phase_ = "warmup";
    double predictedUs_ = 0.0;
    double lastActualUs_ = 0.0;
    int64_t replans_ = 0;
};

} // namespace Compute
