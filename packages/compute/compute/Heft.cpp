#include "Heft.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <set>

namespace Compute {
namespace {

double medianOf(std::vector<double>& values) {
    if (values.empty()) return 0.0;
    const size_t n = values.size();
    const size_t mid = n / 2;
    std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(mid));
    const double upper = values[mid];
    if (n % 2 == 1) return upper;
    const double lower = *std::max_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid));
    return 0.5 * (lower + upper);
}

double floorForDevice(std::string_view device) noexcept {
    return device.starts_with("gpu") ? CostModel::GpuFloorUs : CostModel::CpuFloorUs;
}

std::vector<std::string> probingDevices(const ProgramSnapshot& prog, std::span<const std::string> devices) {
    std::vector<std::string> out;
    for (const auto& dev : devices) {
        const bool anySupport = std::ranges::any_of(
            prog.stages, [&](const auto& st) { return std::ranges::find(st.devices, dev) != st.devices.end(); });
        if (anySupport) out.push_back(dev);
    }
    return out;
}

void applyProbeDevice(const ProgramSnapshot& prog, std::string_view probeDev, Placement& placement) {
    std::map<std::pair<std::string, size_t>, std::string> overrides;
    for (const auto& st : prog.stages) {
        if (std::ranges::find(st.devices, probeDev) != st.devices.end() || st.devices.empty()) continue;
        for (size_t p = 0; p < std::max<size_t>(1, prog.parts); ++p) overrides[{st.name, p}] = st.devices.front();
    }
    (void)placement.setProgramAssignment(prog.name, std::string(probeDev), std::move(overrides));
}

std::vector<std::string> commonDevices(const ProgramSnapshot& prog, std::span<const std::string> devices) {
    std::vector<std::string> out;
    for (const auto& dev : devices) {
        bool allSupport = !prog.stages.empty();
        for (const auto& st : prog.stages) {
            if (std::ranges::find(st.devices, dev) == st.devices.end()) {
                allSupport = false;
                break;
            }
        }
        if (allSupport) out.push_back(dev);
    }
    return out;
}

bool stageSupports(const ProgramSnapshot& prog, std::string_view stageName, std::string_view device) {
    for (const auto& st : prog.stages) {
        if (st.name == stageName) return std::ranges::find(st.devices, device) != st.devices.end();
    }
    return false;
}

double findSlot(const std::vector<std::pair<double, double>>& busy, double ready, double dur) {
    if (dur <= 0.0) return ready;
    double cursor = ready;
    for (const auto& [start, end] : busy) {
        if (end <= cursor) continue;
        if (cursor + dur <= start) return cursor;
        cursor = std::max(cursor, end);
    }
    return cursor;
}

using AdjList = std::vector<std::vector<std::pair<uint32_t, uint64_t>>>;

bool buildGraphAndTopo(const ProgramSnapshot& prog, AdjList& succ, AdjList& pred, std::vector<uint32_t>& topo) {
    const size_t n = prog.ops.size();
    succ.assign(n, {});
    pred.assign(n, {});
    std::vector<uint32_t> inDeg(n, 0);
    for (const auto& e : prog.edges) {
        if (e.fromOp == UINT32_MAX || e.fromOp >= n || e.toOp >= n || e.fromOp == e.toOp) continue;
        succ[e.fromOp].push_back({e.toOp, e.bytes});
        pred[e.toOp].push_back({e.fromOp, e.bytes});
        ++inDeg[e.toOp];
    }
    std::queue<uint32_t> q;
    for (uint32_t i = 0; i < n; ++i)
        if (inDeg[i] == 0) q.push(i);
    topo.clear();
    while (!q.empty()) {
        const uint32_t u = q.front();
        q.pop();
        topo.push_back(u);
        for (const auto& [v, _] : succ[u])
            if (--inDeg[v] == 0) q.push(v);
    }
    return topo.size() == n;
}

void insertSlot(std::vector<std::pair<double, double>>& busy, double start, double end) {
    const auto it = std::ranges::lower_bound(busy, start, {}, &std::pair<double, double>::first);
    busy.insert(it, {start, end});
}

ProgramSnapshot computeOnlySnapshot(const ProgramSnapshot& prog) {
    const bool hasCopy = std::ranges::any_of(prog.ops, [](const OpInfo& op) { return op.kind == OpKind::Copy; });
    if (!hasCopy) return prog;
    ProgramSnapshot out = prog;
    out.ops.clear();
    out.opTimings.clear();
    out.edges.clear();
    std::vector<uint32_t> oldToNew(prog.ops.size(), UINT32_MAX);
    std::vector<uint32_t> copySrc(prog.ops.size(), UINT32_MAX);
    for (const auto& e : prog.edges)
        if (e.toOp < prog.ops.size() && prog.ops[e.toOp].kind == OpKind::Copy) copySrc[e.toOp] = e.fromOp;
    for (size_t i = 0; i < prog.ops.size(); ++i) {
        if (prog.ops[i].kind != OpKind::Run) continue;
        oldToNew[i] = uint32_t(out.ops.size());
        auto op = prog.ops[i];
        op.id = oldToNew[i];
        out.ops.push_back(std::move(op));
        if (i < prog.opTimings.size()) out.opTimings.push_back(prog.opTimings[i]);
    }
    for (const auto& e : prog.edges) {
        if (e.toOp >= prog.ops.size() || prog.ops[e.toOp].kind != OpKind::Run) continue;
        uint32_t from = e.fromOp;
        if (from < prog.ops.size() && prog.ops[from].kind == OpKind::Copy) from = copySrc[from];
        auto edge = e;
        edge.fromOp = (from < oldToNew.size()) ? oldToNew[from] : UINT32_MAX;
        edge.toOp = oldToNew[e.toOp];
        out.edges.push_back(std::move(edge));
    }
    return out;
}

} // namespace

void CostModel::clear() {
    totalRows_ = 0;
    samples_.clear();
}

void CostModel::setTotalRows(size_t totalRows) {
    if (totalRows_ != 0 && totalRows != totalRows_) samples_.clear();
    totalRows_ = totalRows;
}

void CostModel::recordStage(std::string_view stage, std::string_view device, size_t partRows, double us) {
    if (partRows == 0 || !std::isfinite(us) || us < 0.0) return;
    auto& queue = samples_[{std::string(stage), std::string(device)}];
    if (queue.size() >= WindowSize) queue.pop_front();
    queue.push_back({.rows = partRows, .us = us});
}

size_t CostModel::sampleCount(std::string_view stage, std::string_view device) const {
    const auto it = samples_.find({std::string(stage), std::string(device)});
    return it != samples_.end() ? it->second.size() : 0;
}

std::optional<double> CostModel::estimateStageUs(std::string_view stage, std::string_view device,
                                                 size_t targetRows) const {
    const auto it = samples_.find({std::string(stage), std::string(device)});
    if (it == samples_.end() || it->second.empty()) return std::nullopt;
    const double floorUs = floorForDevice(device);
    std::vector<double> scaled;
    scaled.reserve(it->second.size());
    for (const auto& sample : it->second) {
        if (sample.rows == targetRows || sample.rows == 0) {
            scaled.push_back(sample.us);
        } else {
            const double ratio = static_cast<double>(targetRows) / static_cast<double>(sample.rows);
            scaled.push_back(floorUs + std::max(0.0, sample.us - floorUs) * ratio);
        }
    }
    return medianOf(scaled);
}

std::vector<StageCostSnapshot> CostModel::snapshot() const {
    std::vector<StageCostSnapshot> out;
    out.reserve(samples_.size());
    for (const auto& [key, queue] : samples_) {
        if (queue.empty()) continue;
        const size_t rows = queue.back().rows;
        const double floorUs = floorForDevice(key.second);
        std::vector<double> scaled;
        scaled.reserve(queue.size());
        for (const auto& s : queue) {
            if (s.rows == rows || s.rows == 0)
                scaled.push_back(s.us);
            else
                scaled.push_back(floorUs + std::max(0.0, s.us - floorUs) *
                                               (static_cast<double>(rows) / static_cast<double>(s.rows)));
        }
        out.push_back({.stage = key.first,
                       .device = key.second,
                       .rows = rows,
                       .medianUs = medianOf(scaled),
                       .samples = queue.size()});
    }
    return out;
}

void HeftProgramState::setExternalLoad(const std::map<std::string, double>& loadUs) {
    if (loadUs == externalLoadUs_) return;
    externalLoadUs_ = loadUs;
    forceReplan_ = true;
}

void HeftProgramState::reset() {
    costModel_.clear();
    externalLoadUs_.clear();
    deviceLoadUs_.clear();
    forceReplan_ = false;
    hasAppliedPlan_ = false;
    wantsFresh_ = true;
    lastDevices_.clear();
    lastStepCount_ = 0;
    probingIndex_.reset();
    skipNextSample_ = false;
    probeSamples_ = 0;
    stepsSincePlan_ = 0;
    phase_ = "warmup";
    predictedUs_ = 0.0;
    lastActualUs_ = 0.0;
    replans_ = 0;
}

double HeftProgramState::evalTransfer(std::string_view fromDev, std::string_view toDev, uint64_t bytes) const {
    if (fromDev == toDev || bytes == 0) return 0.0;
    if (transferCost_) return transferCost_(fromDev, toDev, bytes);
    return CostModel::DefaultCopyLatencyUs + static_cast<double>(bytes) / CostModel::DefaultCopyBytesPerUs;
}

double HeftProgramState::stageEstimate(std::string_view stage, std::string_view device, size_t rows) const {
    if (const auto est = costModel_.estimateStageUs(stage, device, std::max<size_t>(1, rows))) return *est;
    return floorForDevice(device);
}

HeftProgramState::Candidate HeftProgramState::evaluateUniform(const ProgramSnapshot& prog,
                                                              std::string_view device) const {
    Candidate cand;
    cand.baseDevice = std::string(device);
    double total = 0.0;
    for (const auto& op : prog.ops) {
        const size_t rows = op.part < prog.partRows.size() ? prog.partRows[op.part] : 1;
        total += stageEstimate(op.stageName, device, rows);
    }
    const double ext = externalLoadUs_.contains(std::string(device)) ? externalLoadUs_.at(std::string(device)) : 0.0;
    cand.makespanUs = total;
    cand.scoreUs = total + ext;
    cand.deviceLoadUs[std::string(device)] = total;
    return cand;
}

HeftProgramState::Candidate HeftProgramState::evaluateSchedule(
    const ProgramSnapshot& prog,
    const std::function<std::string(std::string_view stage, size_t part, std::string_view fallback)>& resolveDev)
    const {
    const size_t n = prog.ops.size();
    std::vector<std::vector<std::pair<uint32_t, uint64_t>>> pred(n);
    for (const auto& e : prog.edges) {
        if (e.fromOp != UINT32_MAX && e.fromOp < n && e.toOp < n && e.fromOp != e.toOp)
            pred[e.toOp].push_back({e.fromOp, e.bytes});
    }
    std::vector<std::string> assigned(n);
    std::vector<double> finish(n, 0.0);
    std::map<std::string, std::vector<std::pair<double, double>>> busy;
    std::map<std::string, double> load;
    double makespan = 0.0;

    for (size_t i = 0; i < n; ++i) {
        const auto& op = prog.ops[i];
        const std::string fallback = op.deviceId.empty() ? std::string("cpu0") : op.deviceId;
        const std::string dev = resolveDev(op.stageName, op.part, fallback);
        assigned[i] = dev;
        double ready = 0.0;
        for (const auto& [p, bytes] : pred[i])
            ready = std::max(ready, finish[p] + evalTransfer(assigned[p], dev, bytes));
        const size_t rows = op.part < prog.partRows.size() ? prog.partRows[op.part] : 1;
        const double dur = stageEstimate(op.stageName, dev, rows);
        const double start = findSlot(busy[dev], ready, dur);
        insertSlot(busy[dev], start, start + dur);
        finish[i] = start + dur;
        load[dev] += dur;
        makespan = std::max(makespan, finish[i]);
    }
    double maxWithExt = makespan;
    for (const auto& [dev, l] : load) {
        const double ext = externalLoadUs_.contains(dev) ? externalLoadUs_.at(dev) : 0.0;
        maxWithExt = std::max(maxWithExt, l + ext);
    }
    return {.makespanUs = makespan, .scoreUs = maxWithExt, .deviceLoadUs = std::move(load)};
}

HeftProgramState::Candidate HeftProgramState::evaluateCurrent(const ProgramSnapshot& prog,
                                                              const Placement& placement) const {
    return evaluateSchedule(prog, [&](std::string_view stage, size_t part, std::string_view fallback) {
        return placement.resolve(prog.name, stage, part, fallback);
    });
}

std::vector<double> computeUpwardRanks(const ProgramSnapshot& prog, std::span<const std::string> devices,
                                       const AdjList& succ, const std::vector<uint32_t>& topo, const auto& stageEst,
                                       const auto& xferEst) {
    const size_t n = prog.ops.size();
    std::vector<double> avgExec(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const size_t rows = prog.ops[i].part < prog.partRows.size() ? prog.partRows[prog.ops[i].part] : 1;
        double sum = 0.0;
        size_t cnt = 0;
        for (const auto& dev : devices) {
            if (!stageSupports(prog, prog.ops[i].stageName, dev)) continue;
            sum += stageEst(prog.ops[i].stageName, dev, rows);
            ++cnt;
        }
        avgExec[i] = cnt > 0 ? sum / static_cast<double>(cnt) : 0.0;
    }

    std::vector<double> rank(n, 0.0);
    for (auto it = topo.rbegin(); it != topo.rend(); ++it) {
        const uint32_t u = *it;
        double maxSucc = 0.0;
        for (const auto& [v, bytes] : succ[u]) {
            double avgComm = 0.0;
            size_t pairs = 0;
            for (const auto& du : devices)
                for (const auto& dv : devices)
                    if (stageSupports(prog, prog.ops[u].stageName, du) &&
                        stageSupports(prog, prog.ops[v].stageName, dv)) {
                        avgComm += xferEst(du, dv, bytes);
                        ++pairs;
                    }
            maxSucc = std::max(maxSucc, (pairs > 0 ? avgComm / static_cast<double>(pairs) : 0.0) + rank[v]);
        }
        rank[u] = avgExec[u] + maxSucc;
    }
    return rank;
}

HeftProgramState::Candidate HeftProgramState::evaluateHeft(const ProgramSnapshot& prog,
                                                           std::span<const std::string> devices) const {
    const size_t n = prog.ops.size();
    if (n == 0 || devices.empty()) return {};

    AdjList succ, pred;
    std::vector<uint32_t> topo;
    if (!buildGraphAndTopo(prog, succ, pred, topo)) return evaluateUniform(prog, devices.front());

    const auto stageEst = [&](std::string_view st, std::string_view dev, size_t rows) {
        return stageEstimate(st, dev, rows);
    };
    const auto xferEst = [&](std::string_view from, std::string_view to, uint64_t bytes) {
        return evalTransfer(from, to, bytes);
    };
    const auto rank = computeUpwardRanks(prog, devices, succ, topo, stageEst, xferEst);

    std::vector<uint32_t> order(n);
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return rank[a] > rank[b]; });

    std::map<std::string, std::vector<std::pair<double, double>>> busy;
    for (const auto& [dev, ext] : externalLoadUs_) {
        if (ext > 0.0) busy[dev].push_back({0.0, ext});
    }
    std::vector<std::string> assigned(n);
    std::vector<double> finish(n, 0.0);
    std::map<std::string, double> load;
    double makespan = 0.0;

    for (const uint32_t u : order) {
        const auto& op = prog.ops[u];
        const size_t rows = op.part < prog.partRows.size() ? prog.partRows[op.part] : 1;
        std::string bestDev;
        double bestStart = 0.0;
        double bestFinish = std::numeric_limits<double>::infinity();
        double bestDur = 0.0;

        for (const auto& dev : devices) {
            if (!stageSupports(prog, op.stageName, dev)) continue;
            double ready = 0.0;
            for (const auto& [p, bytes] : pred[u])
                ready = std::max(ready, finish[p] + evalTransfer(assigned[p], dev, bytes));
            const double dur = stageEstimate(op.stageName, dev, rows);
            const double start = findSlot(busy[dev], ready, dur);
            if (start + dur < bestFinish) {
                bestFinish = start + dur;
                bestStart = start;
                bestDev = dev;
                bestDur = dur;
            }
        }
        if (bestDev.empty()) continue;
        insertSlot(busy[bestDev], bestStart, bestFinish);
        assigned[u] = bestDev;
        finish[u] = bestFinish;
        load[bestDev] += bestDur;
        makespan = std::max(makespan, bestFinish);
    }

    // Pick the most frequent device as the program-wide default, keeping only differing ops as overrides.
    std::map<std::string, size_t> counts;
    for (const auto& dev : assigned)
        if (!dev.empty()) ++counts[dev];
    Candidate cand;
    cand.baseDevice = devices.front();
    size_t bestCount = 0;
    for (const auto& [dev, count] : counts) {
        if (count > bestCount) {
            bestCount = count;
            cand.baseDevice = dev;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        if (!assigned[i].empty() && assigned[i] != cand.baseDevice)
            cand.opDevices[{prog.ops[i].stageName, prog.ops[i].part}] = assigned[i];
    }
    cand.makespanUs =
        evaluateSchedule(prog, [&](std::string_view stage, size_t part, std::string_view) {
            if (const auto it = cand.opDevices.find({std::string(stage), part}); it != cand.opDevices.end())
                return it->second;
            return cand.baseDevice;
        }).makespanUs;
    cand.scoreUs = makespan;
    cand.deviceLoadUs = std::move(load);
    return cand;
}

void HeftProgramState::applyPlan(const ProgramSnapshot& prog, std::span<const std::string> devices,
                                 Placement& placement) {
    Candidate best = evaluateHeft(prog, devices);
    for (const auto& dev : commonDevices(prog, devices)) {
        auto u = evaluateUniform(prog, dev);
        if (best.baseDevice.empty() || u.scoreUs < best.scoreUs) best = std::move(u);
    }
    if (best.baseDevice.empty()) return;

    const auto cur = evaluateCurrent(prog, placement);
    const bool improve = !hasAppliedPlan_ || forceReplan_ ||
                         (cur.scoreUs > 0.0 && (cur.scoreUs - best.scoreUs) > hysteresis * cur.scoreUs);
    forceReplan_ = false;
    stepsSincePlan_ = 0;
    phase_ = "active";
    wantsFresh_ = false;

    if (improve) {
        if (placement.setProgramAssignment(prog.name, best.baseDevice, best.opDevices) && hasAppliedPlan_) ++replans_;
        hasAppliedPlan_ = true;
        predictedUs_ = best.makespanUs;
        deviceLoadUs_ = std::move(best.deviceLoadUs);
    } else {
        predictedUs_ = cur.makespanUs;
        deviceLoadUs_ = cur.deviceLoadUs;
    }
}

void HeftProgramState::observe(const ProgramSnapshot& rawProg, std::span<const std::string> devices,
                               Placement& placement) {
    const ProgramSnapshot prog = computeOnlySnapshot(rawProg);
    if (devices.empty() || prog.ops.empty()) return;
    if (devices.size() != lastDevices_.size() || !std::equal(devices.begin(), devices.end(), lastDevices_.begin())) {
        lastDevices_.assign(devices.begin(), devices.end());
        costModel_.clear();
        probingIndex_.reset();
        hasAppliedPlan_ = false;
        phase_ = "warmup";
        wantsFresh_ = true;
    }

    size_t totalRows = 0;
    for (const size_t r : prog.partRows) totalRows += r;
    costModel_.setTotalRows(totalRows);

    if (prog.lastStepUs > 0.0) lastActualUs_ = prog.lastStepUs;

    const bool newStep = prog.stepCount != lastStepCount_;
    if (newStep) lastStepCount_ = prog.stepCount;

    if (phase_ == "warmup") {
        const auto probeDevs = probingDevices(prog, devices);
        if (probeDevs.empty()) {
            phase_ = "active";
            wantsFresh_ = false;
            return;
        }
        if (!probingIndex_) {
            probingIndex_ = 0;
            probeSamples_ = 0;
            skipNextSample_ = true;
            applyProbeDevice(prog, probeDevs[0], placement);
            return;
        }
        if (!newStep) return;
        if (skipNextSample_) {
            skipNextSample_ = false;
            return;
        }
        const bool freshTimings = prog.opTimings.size() == prog.ops.size() &&
                                  (prog.opTimingsStep == 0 || prog.opTimingsStep == prog.stepCount);
        if (freshTimings) {
            for (size_t i = 0; i < prog.ops.size(); ++i) {
                const auto& op = prog.ops[i];
                const size_t rows = op.part < prog.partRows.size() ? prog.partRows[op.part] : 1;
                costModel_.recordStage(op.stageName, op.deviceId, rows, prog.opTimings[i].durUs);
            }
            ++probeSamples_;
        }
        if (probeSamples_ >= warmupSteps) {
            const size_t next = *probingIndex_ + 1;
            if (next < probeDevs.size()) {
                probingIndex_ = next;
                probeSamples_ = 0;
                skipNextSample_ = true;
                applyProbeDevice(prog, probeDevs[next], placement);
            } else {
                probingIndex_.reset();
                applyPlan(prog, devices, placement);
            }
        }
        return;
    }

    if (!newStep) return;
    if (prog.opTimings.size() == prog.ops.size() && (prog.opTimingsStep == 0 || prog.opTimingsStep == prog.stepCount)) {
        for (size_t i = 0; i < prog.ops.size(); ++i) {
            const auto& op = prog.ops[i];
            const size_t rows = op.part < prog.partRows.size() ? prog.partRows[op.part] : 1;
            costModel_.recordStage(op.stageName, op.deviceId, rows, prog.opTimings[i].durUs);
        }
    }
    ++stepsSincePlan_;
    wantsFresh_ = (stepsSincePlan_ + 1 >= replanInterval);
    if (stepsSincePlan_ >= replanInterval || forceReplan_) applyPlan(prog, devices, placement);
}

void HeftProgramState::replanIfReady(const ProgramSnapshot& rawProg, std::span<const std::string> devices,
                                     Placement& placement) {
    const ProgramSnapshot prog = computeOnlySnapshot(rawProg);
    if (phase_ == "active" && !devices.empty() && !prog.ops.empty()) applyPlan(prog, devices, placement);
}

ProgramSchedule scheduleProgram(const ProgramSnapshot& prog, const CostModel& model,
                                const TransferCostFn& transferCost) {
    const size_t n = prog.ops.size();
    ProgramSchedule out;
    if (n == 0) return out;
    out.spans.resize(n);

    std::vector<std::vector<uint32_t>> pred(n);
    std::vector<uint64_t> copyBytes(n, 0);
    for (const auto& e : prog.edges) {
        if (e.toOp < n && prog.ops[e.toOp].kind == OpKind::Copy)
            copyBytes[e.toOp] = std::max(copyBytes[e.toOp], e.bytes);
        if (e.fromOp != UINT32_MAX && e.fromOp < n && e.toOp < n && e.fromOp != e.toOp)
            pred[e.toOp].push_back(e.fromOp);
    }

    const auto evalCopy = [&](std::string_view devPair, uint64_t bytes) -> double {
        if (bytes == 0) return 0.0;
        const auto arrow = devPair.find(" -> ");
        if (arrow != std::string_view::npos && transferCost) {
            const std::string_view from = devPair.substr(0, arrow);
            const std::string_view to = devPair.substr(arrow + 4);
            return std::max(0.0, transferCost(from, to, bytes));
        }
        return CostModel::DefaultCopyLatencyUs + static_cast<double>(bytes) / CostModel::DefaultCopyBytesPerUs;
    };

    std::map<std::string, std::vector<std::pair<double, double>>> busy;
    std::vector<double> finish(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const auto& op = prog.ops[i];
        double ready = 0.0;
        for (const uint32_t p : pred[i]) ready = std::max(ready, finish[p]);

        const size_t rows =
            std::max<size_t>(1, op.rows ? op.rows : (op.part < prog.partRows.size() ? prog.partRows[op.part] : 1));
        const std::string key = op.kind == OpKind::Copy ? ("copy:" + op.path) : op.stageName;
        double dur = 0.0;
        if (const auto est = model.estimateStageUs(key, op.deviceId, rows)) {
            dur = *est;
        } else if (op.kind == OpKind::Copy) {
            dur = evalCopy(op.deviceId, copyBytes[i]);
        } else if (i < prog.opTimings.size() && prog.opTimings[i].durUs > 0.0) {
            dur = prog.opTimings[i].durUs;
        }

        const double start = findSlot(busy[op.deviceId], ready, dur);
        insertSlot(busy[op.deviceId], start, start + dur);
        finish[i] = start + dur;
        out.spans[i] = {start, finish[i]};
        out.makespanUs = std::max(out.makespanUs, finish[i]);
    }
    return out;
}

} // namespace Compute
