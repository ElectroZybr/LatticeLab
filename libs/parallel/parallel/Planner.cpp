#include "Planner.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <set>

namespace Parallel {

namespace {

std::vector<size_t> splitRowCounts(size_t totalRows, size_t parts) {
    std::vector<size_t> counts(parts, 0);
    if (parts == 0) return counts;
    const size_t base = totalRows / parts;
    const size_t rem = totalRows % parts;
    for (size_t i = 0; i < parts; ++i) counts[i] = base + (i < rem ? 1u : 0u);
    return counts;
}

bool containsDevice(std::span<const uint32_t> devices, uint32_t dev) {
    return std::ranges::find(devices, dev) != devices.end();
}

} // namespace

void HeftPlanner::setTransferCostFn(TransferCostFn fn) {
    std::lock_guard lock(mutex_);
    customTransferCost_ = std::move(fn);
}

void HeftPlanner::setOnStatusChanged(std::function<void()> cb) {
    std::lock_guard lock(mutex_);
    onStatusChanged_ = std::move(cb);
}

void HeftPlanner::setExternalDeviceLoad(std::vector<double> externalLoadUs) {
    std::lock_guard lock(mutex_);
    bool changed = externalDeviceLoad_.size() != externalLoadUs.size();
    if (!changed) {
        for (size_t i = 0; i < externalLoadUs.size(); ++i) {
            if (std::abs(externalDeviceLoad_[i] - externalLoadUs[i]) > 1e-3) {
                changed = true;
                break;
            }
        }
    }
    if (!changed) return;
    externalDeviceLoad_ = std::move(externalLoadUs);
    if (hasAppliedPlan_) forceReplan_ = true;
}

std::string HeftPlanner::phase() const {
    std::lock_guard lock(mutex_);
    return phase_;
}

double HeftPlanner::predictedUs() const {
    std::lock_guard lock(mutex_);
    return predictedUs_;
}

double HeftPlanner::lastActualUs() const {
    std::lock_guard lock(mutex_);
    return lastActualUs_;
}

int64_t HeftPlanner::replans() const {
    std::lock_guard lock(mutex_);
    return replans_;
}

std::vector<double> HeftPlanner::currentDeviceLoadUs() const {
    std::lock_guard lock(mutex_);
    return currentDeviceLoadUs_;
}

std::vector<StageCostSnapshot> HeftPlanner::costSnapshot() const {
    std::lock_guard lock(mutex_);
    return costModel_.snapshot();
}

void HeftPlanner::reset() {
    std::function<void()> notify;
    {
        std::lock_guard lock(mutex_);
        resetStateLocked();
        replans_ = 0;
        notify = onStatusChanged_;
    }
    if (notify) notify();
}

void HeftPlanner::resetStateLocked() {
    costModel_.clear();
    lastDevices_.clear();
    lastComputeStages_.clear();
    initialRules_.clear();
    initialRulesCaptured_ = false;
    probingDevice_.reset();
    settleRemaining_ = 0;
    hasAppliedPlan_ = false;
    forceReplan_ = false;
    stepsSincePlan_ = 0;
    phase_ = "warmup";
    predictedUs_ = 0.0;
    lastActualUs_ = 0.0;
    currentDeviceLoadUs_.clear();
    wantsFresh_.store(true, std::memory_order_release);
}

double HeftPlanner::evalTransferLocked(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes) const {
    if (fromDevice == toDevice || bytes == 0) return 0.0;
    if (customTransferCost_) return customTransferCost_(fromDevice, toDevice, bytes);
    return costModel_.estimateTransferUs(fromDevice, toDevice, bytes);
}

double HeftPlanner::scoreCandidateLocked(const CandidatePlan& cand) const {
    double score = cand.makespanUs;
    if (!std::isfinite(score)) return score;
    const size_t n = std::min(externalDeviceLoad_.size(), cand.deviceLoadUs.size());
    for (size_t d = 0; d < n; ++d) { score = std::max(score, externalDeviceLoad_[d] + cand.deviceLoadUs[d]); }
    return score;
}

HeftPlanner::CandidatePlan HeftPlanner::buildUniformCandidateLocked(const StepObservation& obs, uint32_t device) const {
    CandidatePlan plan;
    plan.makespanUs = std::numeric_limits<double>::infinity();
    plan.activePartCount = 1;
    if (obs.totalRows == 0 || obs.deviceNames.empty() || device >= obs.deviceNames.size()) return plan;

    std::vector<StageBuildSpec> specs;
    std::vector<std::string> stageNames;
    std::vector<std::vector<uint32_t>> partDevices;
    specs.reserve(obs.stages.size());
    stageNames.reserve(obs.stages.size());
    partDevices.reserve(obs.stages.size());

    for (const auto& stage : obs.stages) {
        stageNames.push_back(stage.name);
        if (!stage.access) {
            specs.push_back({.name = stage.name,
                             .access = std::nullopt,
                             .barrierReads = stage.barrierReads,
                             .publishReads = stage.publishReads,
                             .partDevices = {},
                             .barrierDevice = 0});
            partDevices.push_back({});
            continue;
        }
        if (!containsDevice(stage.supportedDevices, device)) return plan;
        specs.push_back({.name = stage.name,
                         .access = stage.access,
                         .barrierReads = {},
                         .publishReads = {},
                         .partDevices = {device},
                         .barrierDevice = 0});
        partDevices.push_back({device});
    }

    static const std::map<std::type_index, uint64_t> kEmptyBytes;
    const auto& fieldBytes = obs.fieldBufferBytes ? *obs.fieldBufferBytes : kEmptyBytes;
    const std::vector<uint32_t> activeParts{0u};
    const auto stageCost = [&](uint32_t s, uint32_t /*part*/, uint32_t d) -> double {
        const auto est = costModel_.estimateStageUs(obs.stages[s].name, d, obs.totalRows);
        return est.value_or(std::numeric_limits<double>::infinity());
    };
    const TransferCostFn xfer = [&](uint32_t from, uint32_t to, uint64_t bytes) {
        return evalTransferLocked(from, to, bytes);
    };

    const auto prof = evaluateSteadyStateProfile(specs, 1, activeParts, uint32_t(obs.deviceNames.size()), stageCost,
                                                 fieldBytes, xfer);
    plan.makespanUs = prof.makespanUs;
    plan.deviceLoadUs = prof.deviceLoadUs;
    plan.rules = {{"*", "*", obs.deviceNames[device]}};
    return plan;
}

HeftPlanner::CandidatePlan HeftPlanner::buildCandidateForPartsLocked(const StepObservation& obs,
                                                                     size_t partCount) const {
    CandidatePlan plan;
    plan.makespanUs = std::numeric_limits<double>::infinity();
    plan.activePartCount = partCount;
    if (partCount == 0 || obs.totalRows == 0 || obs.deviceNames.empty()) return plan;

    const uint32_t devCount = uint32_t(obs.deviceNames.size());
    const auto partRowCounts = splitRowCounts(obs.totalRows, partCount);
    std::vector<uint32_t> activeParts(partCount);
    std::iota(activeParts.begin(), activeParts.end(), 0u);

    // Build baseline all-CPU0 DAG for extracting compute task nodes and data dependencies.
    std::vector<StageBuildSpec> baseSpecs;
    baseSpecs.reserve(obs.stages.size());
    for (const auto& stage : obs.stages) {
        if (!stage.access) {
            baseSpecs.push_back({.name = stage.name,
                                 .access = std::nullopt,
                                 .barrierReads = stage.barrierReads,
                                 .publishReads = stage.publishReads,
                                 .partDevices = {},
                                 .barrierDevice = 0});
        } else {
            baseSpecs.push_back({.name = stage.name,
                                 .access = stage.access,
                                 .barrierReads = {},
                                 .publishReads = {},
                                 .partDevices = std::vector<uint32_t>(partCount, 0u),
                                 .barrierDevice = 0});
        }
    }
    BuildContext baseCtx;
    baseCtx.activeParts = activeParts;
    const Program baseProg = build(baseSpecs, partCount, baseCtx);

    static const std::map<std::type_index, uint64_t> kEmptyBytes;
    const auto& fieldBytes = obs.fieldBufferBytes ? *obs.fieldBufferBytes : kEmptyBytes;

    std::vector<int32_t> instToTask(baseProg.instructions.size(), -1);
    std::vector<HeftTask> tasks;
    for (size_t k = 0; k < baseProg.instructions.size(); ++k) {
        const auto& inst = baseProg.instructions[k];
        if (inst.kind != InstructionKind::Run) continue;
        const auto& stage = obs.stages[inst.stage];
        std::vector<double> execUs(devCount, std::numeric_limits<double>::infinity());
        for (const uint32_t d : stage.supportedDevices) {
            if (d >= devCount) continue;
            if (const auto est = costModel_.estimateStageUs(stage.name, d, partRowCounts[inst.part])) execUs[d] = *est;
        }
        instToTask[k] = int32_t(tasks.size());
        tasks.push_back({.stage = inst.stage, .part = inst.part, .stageName = stage.name, .execUs = std::move(execUs)});
    }
    if (tasks.empty()) return plan;

    std::vector<HeftEdge> edges;
    for (size_t k = 0; k < baseProg.instructions.size(); ++k) {
        const int32_t toTask = instToTask[k];
        if (toTask < 0) continue;
        const auto& inst = baseProg.instructions[k];
        std::map<uint32_t, std::set<FieldPartKey>> fieldsByProducer;
        for (const auto& in : inst.inputs) {
            if (in.producer == Input::StepStart) continue;
            if (instToTask[in.producer] < 0) continue;
            fieldsByProducer[uint32_t(instToTask[in.producer])].insert({in.name.field, in.part});
        }
        for (const auto& [fromTask, fieldSet] : fieldsByProducer) {
            uint64_t bytes = 0;
            for (const auto& key : fieldSet) {
                if (const auto it = fieldBytes.find(key.first); it != fieldBytes.end()) bytes += it->second;
            }
            edges.push_back({.from = fromTask, .to = uint32_t(toTask), .bytes = bytes});
        }
        // Preserve any barrier ordering edges not already captured by field inputs.
        for (const uint32_t dep : inst.after) {
            if (instToTask[dep] >= 0 && !fieldsByProducer.contains(uint32_t(instToTask[dep])))
                edges.push_back({.from = uint32_t(instToTask[dep]), .to = uint32_t(toTask), .bytes = 0});
        }
    }

    const TransferCostFn xfer = [&](uint32_t from, uint32_t to, uint64_t bytes) {
        return evalTransferLocked(from, to, bytes);
    };

    // Pass 1: initial HEFT without steady-state start penalties.
    HeftInput input{.tasks = tasks, .edges = edges, .deviceCount = devCount, .startTransferUs = {}, .transferUs = xfer};
    HeftResult res = planHeft(input);

    // Pass 2: account for steady-state StepStart field ownership from Pass 1's last writers.
    std::map<FieldPartKey, uint32_t> lastWriterDev;
    for (size_t t = 0; t < tasks.size(); ++t) {
        const auto& task = tasks[t];
        const auto& access = obs.stages[task.stage].access;
        if (!access) continue;
        for (const auto& w : access->writes) lastWriterDev[{w.field, task.part}] = res.deviceOf[t];
    }
    input.startTransferUs.assign(tasks.size(), std::vector<double>(devCount, 0.0));
    for (size_t k = 0; k < baseProg.instructions.size(); ++k) {
        const int32_t tIdx = instToTask[k];
        if (tIdx < 0) continue;
        std::set<std::pair<FieldPartKey, uint32_t>> startKeys;
        for (const auto& in : baseProg.instructions[k].inputs) {
            if (in.producer != Input::StepStart) continue;
            const FieldPartKey key{in.name.field, in.part};
            if (const auto it = lastWriterDev.find(key); it != lastWriterDev.end()) startKeys.insert({key, it->second});
        }
        for (uint32_t d = 0; d < devCount; ++d) {
            double penalty = 0.0;
            for (const auto& [key, ownerDev] : startKeys) {
                if (ownerDev == d) continue;
                const uint64_t bytes = fieldBytes.contains(key.first) ? fieldBytes.at(key.first) : 0;
                penalty += xfer(ownerDev, d, bytes);
            }
            input.startTransferUs[size_t(tIdx)][d] = penalty;
        }
    }
    res = planHeft(input);

    std::vector<StageBuildSpec> candidateSpecs = baseSpecs;
    std::vector<std::string> stageNames;
    std::vector<std::vector<uint32_t>> partDevices(obs.stages.size());
    stageNames.reserve(obs.stages.size());
    for (size_t s = 0; s < obs.stages.size(); ++s) {
        stageNames.push_back(obs.stages[s].name);
        if (obs.stages[s].access) partDevices[s].assign(partCount, 0u);
    }
    for (size_t t = 0; t < tasks.size(); ++t) { partDevices[tasks[t].stage][tasks[t].part] = res.deviceOf[t]; }
    for (size_t s = 0; s < obs.stages.size(); ++s) {
        if (obs.stages[s].access) candidateSpecs[s].partDevices = partDevices[s];
    }

    const auto stageCost = [&](uint32_t s, uint32_t p, uint32_t d) -> double {
        const auto est = costModel_.estimateStageUs(obs.stages[s].name, d, partRowCounts[p]);
        return est.value_or(std::numeric_limits<double>::infinity());
    };
    const auto prof =
        evaluateSteadyStateProfile(candidateSpecs, partCount, activeParts, devCount, stageCost, fieldBytes, xfer);
    plan.makespanUs = prof.makespanUs;
    plan.deviceLoadUs = prof.deviceLoadUs;
    plan.rules = rulesFromAssignment(stageNames, partDevices, activeParts, obs.deviceNames);
    return plan;
}

SteadyStateProfile HeftPlanner::evaluateRulesLocked(const StepObservation& obs,
                                                    std::span<const PlacementRule> rules) const {
    SteadyStateProfile emptyProf;
    emptyProf.makespanUs = std::numeric_limits<double>::infinity();
    if (obs.totalRows == 0 || obs.deviceNames.empty()) return emptyProf;
    const size_t maxParts = std::min(obs.partRows.size(), obs.deviceNames.size());
    const size_t partSlots = std::max<size_t>(1, maxParts);

    const auto resolveIdx = [&](std::string_view stageName, uint32_t part) -> uint32_t {
        const std::string devName = resolvePlacement(rules, stageName, part, obs.deviceNames.front());
        for (uint32_t d = 0; d < obs.deviceNames.size(); ++d) {
            if (obs.deviceNames[d] == devName) return d;
        }
        return 0u;
    };

    // Determine whether the placement uses 1 active BSP part or splits across parts.
    bool multiPart = false;
    if (partSlots > 1) {
        for (const auto& stage : obs.stages) {
            if (!stage.access) continue;
            const uint32_t firstDev = resolveIdx(stage.name, 0u);
            for (uint32_t p = 1; p < partSlots; ++p) {
                if (resolveIdx(stage.name, uint32_t(p)) != firstDev) {
                    multiPart = true;
                    break;
                }
            }
            if (multiPart) break;
        }
    }
    const size_t activeCount = multiPart ? partSlots : 1u;
    const auto partRowCounts = splitRowCounts(obs.totalRows, activeCount);
    std::vector<uint32_t> activeParts(activeCount);
    std::iota(activeParts.begin(), activeParts.end(), 0u);

    std::vector<StageBuildSpec> specs;
    specs.reserve(obs.stages.size());
    for (const auto& stage : obs.stages) {
        if (!stage.access) {
            specs.push_back({.name = stage.name,
                             .access = std::nullopt,
                             .barrierReads = stage.barrierReads,
                             .publishReads = stage.publishReads,
                             .partDevices = {},
                             .barrierDevice = 0});
            continue;
        }
        std::vector<uint32_t> devs(activeCount, 0u);
        for (size_t p = 0; p < activeCount; ++p) devs[p] = resolveIdx(stage.name, uint32_t(p));
        specs.push_back({.name = stage.name,
                         .access = stage.access,
                         .barrierReads = {},
                         .publishReads = {},
                         .partDevices = std::move(devs),
                         .barrierDevice = 0});
    }

    static const std::map<std::type_index, uint64_t> kEmptyBytes;
    const auto& fieldBytes = obs.fieldBufferBytes ? *obs.fieldBufferBytes : kEmptyBytes;
    const auto stageCost = [&](uint32_t s, uint32_t p, uint32_t d) -> double {
        const auto est = costModel_.estimateStageUs(obs.stages[s].name, d, partRowCounts[p]);
        return est.value_or(std::numeric_limits<double>::infinity());
    };
    const TransferCostFn xfer = [&](uint32_t from, uint32_t to, uint64_t bytes) {
        return evalTransferLocked(from, to, bytes);
    };
    return evaluateSteadyStateProfile(specs, activeCount, activeParts, uint32_t(obs.deviceNames.size()), stageCost,
                                      fieldBytes, xfer);
}

namespace {

double computeStepMakespanUs(const Program& prog, std::span<const double> timingsUs, size_t deviceCount) {
    const size_t n = std::min(prog.instructions.size(), timingsUs.size());
    if (n == 0) return 0.0;
    std::vector<double> instFinish(n, 0.0);
    std::vector<double> devFree(std::max<size_t>(1, deviceCount), 0.0);
    double copyFree = 0.0;
    double makespan = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const auto& inst = prog.instructions[k];
        double ready = 0.0;
        for (const uint32_t dep : inst.after)
            if (dep < n) ready = std::max(ready, instFinish[dep]);
        const double dur = (std::isfinite(timingsUs[k]) && timingsUs[k] >= 0.0) ? timingsUs[k] : 0.0;
        if (inst.kind == InstructionKind::Run && inst.device < devFree.size()) {
            const double start = std::max(ready, devFree[inst.device]);
            devFree[inst.device] = instFinish[k] = start + dur;
        } else if (inst.kind == InstructionKind::Copy) {
            const double start = std::max(ready, copyFree);
            copyFree = instFinish[k] = start + dur;
        } else {
            instFinish[k] = ready + dur;
        }
        makespan = std::max(makespan, instFinish[k]);
    }
    return makespan;
}

} // namespace

bool HeftPlanner::applyPlanLocked(const StepObservation& obs, PlacementTable& placement, bool& changedStatus) {
    const uint32_t effectiveInterval = std::max(1u, replanInterval);
    const double effectiveHysteresis = std::clamp(hysteresis, 0.0, 0.95);

    const auto isBetterCandidate = [&](const CandidatePlan& a, const CandidatePlan& b) {
        const double sa = scoreCandidateLocked(a);
        const double sb = scoreCandidateLocked(b);
        if (sa + 1e-9 < sb) return true;
        if (sb + 1e-9 < sa) return false;
        return a.makespanUs + 1e-9 < b.makespanUs;
    };

    CandidatePlan bestOnePart;
    bestOnePart.makespanUs = std::numeric_limits<double>::infinity();
    for (uint32_t d = 0; d < obs.deviceNames.size(); ++d) {
        const auto cand = buildUniformCandidateLocked(obs, d);
        if (isBetterCandidate(cand, bestOnePart)) bestOnePart = cand;
    }
    if (const auto heftOne = buildCandidateForPartsLocked(obs, 1); isBetterCandidate(heftOne, bestOnePart)) {
        bestOnePart = heftOne;
    }

    CandidatePlan best = bestOnePart;
    const size_t maxParts = std::min(obs.partRows.size(), obs.deviceNames.size());
    if (maxParts > 1 && obs.deviceNames.size() > 1) {
        const auto heftMulti = buildCandidateForPartsLocked(obs, maxParts);
        constexpr double kMultiPartGainThreshold = 0.98;
        if (scoreCandidateLocked(heftMulti) < scoreCandidateLocked(bestOnePart) * kMultiPartGainThreshold)
            best = heftMulti;
    }

    const auto currentRules = placement.rules();
    const SteadyStateProfile currentProf = evaluateRulesLocked(obs, currentRules);
    CandidatePlan currentCand;
    currentCand.makespanUs = currentProf.makespanUs;
    currentCand.deviceLoadUs = currentProf.deviceLoadUs;
    const double currentScore = scoreCandidateLocked(currentCand);
    const double bestScore = scoreCandidateLocked(best);

    bool placedNewRules = false;
    if (!hasAppliedPlan_) {
        const bool tableChanged = placement.replaceRules(best.rules);
        if (tableChanged || best.rules != initialRules_) {
            ++replans_;
            placedNewRules = tableChanged;
        }
        hasAppliedPlan_ = true;
        predictedUs_ = best.makespanUs;
        currentDeviceLoadUs_ = best.deviceLoadUs;
        changedStatus = true;
    } else if (std::isfinite(bestScore) &&
               (!std::isfinite(currentScore) || bestScore < currentScore * (1.0 - effectiveHysteresis))) {
        if (placement.replaceRules(best.rules)) {
            ++replans_;
            predictedUs_ = best.makespanUs;
            currentDeviceLoadUs_ = best.deviceLoadUs;
            placedNewRules = true;
        } else {
            predictedUs_ = currentProf.makespanUs;
            currentDeviceLoadUs_ = currentProf.deviceLoadUs;
        }
        changedStatus = true;
    } else {
        const double nextPred = std::isfinite(currentProf.makespanUs) ? currentProf.makespanUs : best.makespanUs;
        if (std::abs(nextPred - predictedUs_) > 1e-3) {
            predictedUs_ = nextPred;
            changedStatus = true;
        }
        currentDeviceLoadUs_ = std::isfinite(currentProf.makespanUs) ? currentProf.deviceLoadUs : best.deviceLoadUs;
    }

    if (phase_ != "active") {
        phase_ = "active";
        changedStatus = true;
    }
    forceReplan_ = false;
    stepsSincePlan_ = 0;
    wantsFresh_.store(effectiveInterval <= 1, std::memory_order_release);
    return placedNewRules;
}

bool HeftPlanner::replanIfReady(const StepObservation& obs, PlacementTable& placement) {
    if (!obs.program || obs.stages.empty() || obs.deviceNames.empty()) return false;
    std::function<void()> notify;
    bool changed = false;
    {
        std::lock_guard lock(mutex_);
        if (!hasAppliedPlan_) return false;
        bool changedStatus = false;
        changed = applyPlanLocked(obs, placement, changedStatus);
        if (changedStatus) notify = onStatusChanged_;
    }
    if (notify) notify();
    return changed;
}

void HeftPlanner::observe(const StepObservation& obs, PlacementTable& placement) {
    if (!obs.program || obs.stages.empty() || obs.deviceNames.empty()) return;

    std::function<void()> notify;
    {
        std::lock_guard lock(mutex_);
        const uint32_t effectiveWarmup = std::max(1u, warmupSteps);
        const uint32_t effectiveInterval = std::max(1u, replanInterval);

        std::vector<std::string> devices(obs.deviceNames.begin(), obs.deviceNames.end());
        std::vector<std::string> computeStages;
        for (const auto& s : obs.stages)
            if (s.access) computeStages.push_back(s.name);

        if (devices != lastDevices_ || computeStages != lastComputeStages_ ||
            (costModel_.totalRows() != 0 && obs.totalRows != costModel_.totalRows())) {
            resetStateLocked();
            lastDevices_ = std::move(devices);
            lastComputeStages_ = std::move(computeStages);
        }
        costModel_.setTotalRows(obs.totalRows);
        lastActualUs_ = computeStepMakespanUs(*obs.program, obs.instructionTimingsUs, obs.deviceNames.size());

        if (!initialRulesCaptured_) {
            initialRules_ = placement.rules();
            initialRulesCaptured_ = true;
        }

        // Record timings from the just-completed step (skipping cold-compile settle step right after
        // switching to a probe device when warmupSteps >= 2).
        const auto& instructions = obs.program->instructions;
        const size_t n = std::min(instructions.size(), obs.instructionTimingsUs.size());
        if (settleRemaining_ > 0) {
            --settleRemaining_;
        } else {
            for (size_t k = 0; k < n; ++k) {
                const auto& inst = instructions[k];
                if (inst.kind == InstructionKind::Run) {
                    if (inst.stage >= obs.stages.size() || inst.part >= obs.partRows.size()) continue;
                    const size_t rows = obs.partRows[inst.part];
                    if (rows == 0) continue;
                    if (inst.device == 0u || obs.gpuTimingsFresh)
                        costModel_.recordStage(obs.stages[inst.stage].name, inst.device, rows,
                                               obs.instructionTimingsUs[k]);
                } else if (inst.kind == InstructionKind::Copy && inst.fromDevice != inst.device && inst.copyField) {
                    if (obs.fieldBufferBytes) {
                        if (const auto it = obs.fieldBufferBytes->find(inst.copyField->field);
                            it != obs.fieldBufferBytes->end()) {
                            costModel_.recordCopy(inst.fromDevice, inst.device, it->second,
                                                  obs.instructionTimingsUs[k]);
                        }
                    }
                }
            }
        }

        // Check if any supported (stage, device) pair still needs warmup samples.
        std::optional<uint32_t> nextProbeDevice;
        for (uint32_t d = 0; d < obs.deviceNames.size(); ++d) {
            bool needsProbe = false;
            for (const auto& stage : obs.stages) {
                if (!stage.access) continue;
                if (!containsDevice(stage.supportedDevices, d)) continue;
                if (costModel_.sampleCount(stage.name, d) < effectiveWarmup) {
                    needsProbe = true;
                    break;
                }
            }
            if (needsProbe) {
                nextProbeDevice = d;
                break;
            }
        }

        if (nextProbeDevice) {
            const uint32_t d = *nextProbeDevice;
            bool changedStatus = false;
            const std::string targetPhase = "probing " + obs.deviceNames[d];
            if (phase_ != targetPhase) {
                phase_ = targetPhase;
                changedStatus = true;
            }
            if (!probingDevice_ || *probingDevice_ != d) {
                std::vector<PlacementRule> probeRules;
                probeRules.push_back({"*", "*", obs.deviceNames[d]});
                for (const auto& stage : obs.stages) {
                    if (!stage.access || stage.supportedDevices.empty()) continue;
                    if (!containsDevice(stage.supportedDevices, d))
                        probeRules.push_back({stage.name, "*", obs.deviceNames[stage.supportedDevices.front()]});
                }
                probingDevice_ = d;
                const bool tableChanged = placement.replaceRules(std::move(probeRules));
                if (tableChanged && effectiveWarmup >= 2) settleRemaining_ = 1;
                changedStatus = true;
            }
            wantsFresh_.store(true, std::memory_order_release);
            if (changedStatus) notify = onStatusChanged_;
        } else {
            probingDevice_.reset();
            settleRemaining_ = 0;

            if (hasAppliedPlan_ && !forceReplan_) {
                ++stepsSincePlan_;
                if (stepsSincePlan_ < effectiveInterval) {
                    wantsFresh_.store(stepsSincePlan_ + 1 >= effectiveInterval, std::memory_order_release);
                    return;
                }
            }

            bool changedStatus = false;
            (void)applyPlanLocked(obs, placement, changedStatus);
            if (changedStatus) notify = onStatusChanged_;
        }
    }
    if (notify) notify();
}

} // namespace Parallel
