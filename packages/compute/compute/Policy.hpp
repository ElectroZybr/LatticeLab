#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

#include <compute/Placement.hpp>
#include <compute/Runtime.hpp>

#include "Heft.hpp"

namespace Compute {

struct FunctionRow {
    std::string program;
    std::string phase;
    double predictedUs = 0.0;
    double actualUs = 0.0;
    double hz = 0.0;
    int64_t replans = 0;

    bool operator==(const FunctionRow&) const = default;
};

struct ModelRow {
    std::string program;
    std::string stage;
    std::string device;
    int64_t rows = 0;
    double us = 0.0;
    int64_t samples = 0;

    bool operator==(const ModelRow&) const = default;
};

struct PolicyInput {
    std::span<const ProgramSnapshot> programs;
    std::span<const std::string> devices;
    const TransferCostFn* transferCost = nullptr;
};

struct PolicyOutput {
    std::vector<FunctionRow> functions;
    std::vector<ModelRow> model;
    bool wantDetailedTimings = false;
};

/// Полиморфный контракт политики слота `Compute/policy` (`Manual` | `HEFT` | ...).
struct PolicyAPI {
    virtual ~PolicyAPI() = default;
    virtual void tick(const PolicyInput& in, PlacementTable& placement, PolicyOutput& out) = 0;
    virtual void reset() = 0;
};

class ManualPolicy final : public PolicyAPI {
public:
    void tick(const PolicyInput& in, PlacementTable& placement, PolicyOutput& out) override;
    void reset() override {}
};

class HeftPolicy final : public PolicyAPI {
public:
    int64_t warmupStepsParam = 5;
    int64_t replanIntervalParam = 50;
    double hysteresisParam = 0.15;

    uint32_t warmupSteps() const noexcept { return warmupSteps_.load(std::memory_order_acquire); }
    void setWarmupSteps(uint32_t v) noexcept {
        warmupStepsParam = int64_t(v);
        warmupSteps_.store(v, std::memory_order_release);
    }

    uint32_t replanInterval() const noexcept { return replanInterval_.load(std::memory_order_acquire); }
    void setReplanInterval(uint32_t v) noexcept {
        replanIntervalParam = int64_t(v);
        replanInterval_.store(v, std::memory_order_release);
    }

    double hysteresis() const noexcept { return hysteresis_.load(std::memory_order_acquire); }
    void setHysteresis(double v) noexcept {
        hysteresisParam = v;
        hysteresis_.store(v, std::memory_order_release);
    }

    void reprofile() noexcept { reprofileEpoch_.fetch_add(1, std::memory_order_release); }

    void tick(const PolicyInput& in, PlacementTable& placement, PolicyOutput& out) override;
    void reset() override { entries_.clear(); }

private:
    struct ProgramEntry {
        HeftProgramState heft;
        std::vector<std::string> lastStageNames;
        uint64_t reprofileEpochSeen = 0;
    };

    void observePrograms(const PolicyInput& in, PlacementTable& placement);
    void replanActivePrograms(const PolicyInput& in, PlacementTable& placement);
    void collectOutput(const PolicyInput& in, PolicyOutput& out) const;

    std::atomic<uint32_t> warmupSteps_{5};
    std::atomic<uint32_t> replanInterval_{50};
    std::atomic<double> hysteresis_{0.15};
    std::atomic<uint64_t> reprofileEpoch_{0};
    std::map<std::string, ProgramEntry> entries_;
};

} // namespace Compute
