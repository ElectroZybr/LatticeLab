#include "Heft.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <lattice-tools/Exception.hpp>
#include <limits>
#include <numeric>
#include <queue>
#include <set>

namespace Parallel {

using HeftError = Lattice::Exception<HeftResult>;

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

std::string formatPartSpan(uint32_t begin, uint32_t end) {
    if (begin == end) return std::to_string(begin);
    return std::format("{}..{}", begin, end);
}

} // namespace

void CostModel::clear() {
    totalRows_ = 0;
    stageSamples_.clear();
    copySamples_.clear();
}

void CostModel::setTotalRows(size_t totalRows) {
    if (totalRows_ != 0 && totalRows != totalRows_) stageSamples_.clear();
    totalRows_ = totalRows;
}

void CostModel::recordStage(std::string_view stage, uint32_t device, size_t partRows, double us) {
    if (partRows == 0 || !std::isfinite(us) || us < 0.0) return;
    auto& queue = stageSamples_[{std::string(stage), device}];
    if (queue.size() >= WindowSize) queue.pop_front();
    queue.push_back({.rows = partRows, .us = us});
}

size_t CostModel::sampleCount(std::string_view stage, uint32_t device) const {
    for (const auto& [key, samples] : stageSamples_) {
        if (key.second == device && key.first == stage) return samples.size();
    }
    return 0;
}

std::optional<double> CostModel::estimateStageUs(std::string_view stage, uint32_t device, size_t targetPartRows) const {
    const std::deque<StageSample>* found = nullptr;
    for (const auto& [key, samples] : stageSamples_) {
        if (key.second == device && key.first == stage) {
            found = &samples;
            break;
        }
    }
    if (!found || found->empty()) return std::nullopt;
    const double floorUs = (device == 0u) ? CpuFloorUs : GpuFloorUs;
    std::vector<double> scaled;
    scaled.reserve(found->size());
    for (const auto& sample : *found) {
        if (sample.rows == targetPartRows || sample.rows == 0) {
            scaled.push_back(sample.us);
        } else {
            const double ratio = static_cast<double>(targetPartRows) / static_cast<double>(sample.rows);
            const double work = std::max(0.0, sample.us - floorUs);
            scaled.push_back(floorUs + work * ratio);
        }
    }
    return medianOf(scaled);
}

void CostModel::recordCopy(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes, double us) {
    if (fromDevice == toDevice || bytes == 0 || !std::isfinite(us) || us < 0.0) return;
    auto& queue = copySamples_[{fromDevice, toDevice}];
    if (queue.size() >= WindowSize) queue.pop_front();
    queue.push_back({.bytes = bytes, .us = us});
}

double CostModel::estimateTransferUs(uint32_t fromDevice, uint32_t toDevice, uint64_t bytes) const {
    if (fromDevice == toDevice || bytes == 0) return 0.0;
    if (const auto it = copySamples_.find({fromDevice, toDevice}); it != copySamples_.end() && !it->second.empty()) {
        std::vector<double> scaled;
        scaled.reserve(it->second.size());
        constexpr double kTransferLatencyUs = 8.0;
        for (const auto& sample : it->second) {
            if (sample.bytes == bytes) {
                scaled.push_back(sample.us);
            } else {
                const double ratio =
                    static_cast<double>(bytes) / static_cast<double>(std::max<uint64_t>(sample.bytes, 1));
                const double payload = std::max(0.0, sample.us - kTransferLatencyUs);
                scaled.push_back(kTransferLatencyUs + payload * ratio);
            }
        }
        return medianOf(scaled);
    }
    return DefaultCopyLatencyUs + static_cast<double>(bytes) / DefaultCopyBytesPerUs;
}

std::vector<StageCostSnapshot> CostModel::snapshot() const {
    std::vector<StageCostSnapshot> out;
    out.reserve(stageSamples_.size());
    for (const auto& [key, samples] : stageSamples_) {
        if (samples.empty()) continue;
        const size_t rows = samples.back().rows;
        std::vector<double> values;
        values.reserve(samples.size());
        const double floorUs = (key.second == 0u) ? CpuFloorUs : GpuFloorUs;
        for (const auto& sample : samples) {
            if (sample.rows == rows || sample.rows == 0) {
                values.push_back(sample.us);
            } else {
                const double ratio = static_cast<double>(rows) / static_cast<double>(sample.rows);
                values.push_back(floorUs + std::max(0.0, sample.us - floorUs) * ratio);
            }
        }
        out.push_back({.stage = key.first,
                       .device = key.second,
                       .rows = rows,
                       .medianUs = medianOf(values),
                       .samples = samples.size()});
    }
    return out;
}

HeftResult planHeft(const HeftInput& input) {
    const size_t n = input.tasks.size();
    const uint32_t devCount = input.deviceCount;
    if (devCount == 0) throw HeftError("HEFT requires at least one device");
    if (n == 0) return {};

    for (size_t i = 0; i < n; ++i) {
        const auto& exec = input.tasks[i].execUs;
        bool anyFinite = false;
        for (uint32_t d = 0; d < devCount && d < exec.size(); ++d) {
            if (std::isfinite(exec[d]) && exec[d] >= 0.0) {
                anyFinite = true;
                break;
            }
        }
        if (!anyFinite) throw HeftError("HEFT task {} ('{}') has no supported device", i, input.tasks[i].stageName);
    }

    struct AdjEdge {
        uint32_t node = 0;
        uint64_t bytes = 0;
    };
    std::vector<std::vector<AdjEdge>> succ(n);
    std::vector<std::vector<AdjEdge>> pred(n);
    std::vector<uint32_t> inDegree(n, 0);
    for (const auto& edge : input.edges) {
        if (edge.from >= n || edge.to >= n || edge.from == edge.to)
            throw HeftError("HEFT invalid edge {} -> {}", edge.from, edge.to);
        succ[edge.from].push_back({edge.to, edge.bytes});
        pred[edge.to].push_back({edge.from, edge.bytes});
        ++inDegree[edge.to];
    }

    // Topological sort (Kahn).
    std::queue<uint32_t> q;
    for (uint32_t i = 0; i < n; ++i)
        if (inDegree[i] == 0) q.push(i);
    std::vector<uint32_t> topo;
    topo.reserve(n);
    std::vector<uint32_t> topoPos(n, 0);
    while (!q.empty()) {
        const uint32_t u = q.front();
        q.pop();
        topoPos[u] = uint32_t(topo.size());
        topo.push_back(u);
        for (const auto& e : succ[u]) {
            if (--inDegree[e.node] == 0) q.push(e.node);
        }
    }
    if (topo.size() != n) throw HeftError("HEFT graph contains a cycle");

    const auto isSupported = [&](uint32_t task, uint32_t dev) -> bool {
        return dev < input.tasks[task].execUs.size() && std::isfinite(input.tasks[task].execUs[dev]) &&
               input.tasks[task].execUs[dev] >= 0.0;
    };

    const auto avgTransferUs = [&](uint32_t u, uint32_t v, uint64_t bytes) -> double {
        if (bytes == 0 || !input.transferUs) return 0.0;
        double sum = 0.0;
        size_t pairs = 0;
        for (uint32_t du = 0; du < devCount; ++du) {
            if (!isSupported(u, du)) continue;
            for (uint32_t dv = 0; dv < devCount; ++dv) {
                if (!isSupported(v, dv)) continue;
                sum += (du == dv) ? 0.0 : input.transferUs(du, dv, bytes);
                ++pairs;
            }
        }
        return pairs > 0 ? sum / static_cast<double>(pairs) : 0.0;
    };

    // Upward ranks in reverse topological order.
    std::vector<double> rank(n, 0.0);
    for (size_t idx = n; idx-- > 0;) {
        const uint32_t u = topo[idx];
        double wSum = 0.0;
        size_t wCount = 0;
        for (uint32_t d = 0; d < devCount; ++d) {
            if (isSupported(u, d)) {
                wSum += input.tasks[u].execUs[d];
                ++wCount;
            }
        }
        const double avgW = wSum / static_cast<double>(wCount);
        double maxChild = 0.0;
        for (const auto& e : succ[u]) {
            maxChild = std::max(maxChild, avgTransferUs(u, e.node, e.bytes) + rank[e.node]);
        }
        rank[u] = avgW + maxChild;
    }

    std::vector<uint32_t> order(n);
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
        if (rank[a] != rank[b]) return rank[a] > rank[b];
        return topoPos[a] < topoPos[b];
    });

    HeftResult result;
    result.deviceOf.assign(n, 0u);
    result.schedule.reserve(n);
    std::vector<double> finishOf(n, 0.0);
    std::vector<std::vector<std::pair<double, double>>> busy(devCount);

    for (const uint32_t t : order) {
        uint32_t bestDev = 0;
        double bestStart = 0.0;
        double bestFinish = std::numeric_limits<double>::infinity();
        double bestTransferPenalty = std::numeric_limits<double>::infinity();

        for (uint32_t d = 0; d < devCount; ++d) {
            if (!isSupported(t, d)) continue;
            const double startXfer = (t < input.startTransferUs.size() && d < input.startTransferUs[t].size())
                                         ? input.startTransferUs[t][d]
                                         : 0.0;
            double ready = startXfer;
            double transferPenalty = startXfer;
            for (const auto& p : pred[t]) {
                const uint32_t predDev = result.deviceOf[p.node];
                const double xfer = (predDev == d || !input.transferUs) ? 0.0 : input.transferUs(predDev, d, p.bytes);
                ready = std::max(ready, finishOf[p.node] + xfer);
                transferPenalty = std::max(transferPenalty, xfer);
            }

            const double dur = input.tasks[t].execUs[d];
            double slotStart = ready;
            for (const auto& [ivStart, ivEnd] : busy[d]) {
                if (slotStart + dur <= ivStart) break;
                if (slotStart < ivEnd) slotStart = ivEnd;
            }
            const double eft = slotStart + dur;
            constexpr double kEps = 1e-9;
            const bool better = (eft + kEps < bestFinish) ||
                                (std::abs(eft - bestFinish) <= kEps &&
                                 (transferPenalty + kEps < bestTransferPenalty ||
                                  (std::abs(transferPenalty - bestTransferPenalty) <= kEps && d < bestDev)));
            if (better) {
                bestFinish = eft;
                bestStart = slotStart;
                bestDev = d;
                bestTransferPenalty = transferPenalty;
            }
        }

        result.deviceOf[t] = bestDev;
        finishOf[t] = bestFinish;
        result.schedule.push_back({.task = t, .device = bestDev, .startUs = bestStart, .finishUs = bestFinish});
        result.makespanUs = std::max(result.makespanUs, bestFinish);

        auto& intervals = busy[bestDev];
        const auto pos = std::ranges::lower_bound(intervals, bestStart, {}, &std::pair<double, double>::first);
        intervals.insert(pos, {bestStart, bestFinish});
    }

    return result;
}

SteadyStateProfile
evaluateSteadyStateProfile(std::span<const StageBuildSpec> specs, size_t parts,
                           const std::vector<uint32_t>& activeParts, uint32_t deviceCount,
                           const std::function<double(uint32_t stage, uint32_t part, uint32_t device)>& stageCostUs,
                           const std::map<std::type_index, uint64_t>& fieldBytes, const TransferCostFn& transferUs) {
    SteadyStateProfile profile;
    profile.makespanUs = std::numeric_limits<double>::infinity();
    if (deviceCount == 0) return profile;
    profile.deviceLoadUs.assign(deviceCount, 0.0);

    BuildContext ctx;
    ctx.activeParts = activeParts;

    // Steady-state residency:
    // 1. Fields written during the step live on the device of their last writer in the step.
    // 2. Read-only fields never written during the step stay cached on all devices.
    std::map<FieldPartKey, uint32_t> lastWriterDev;
    std::set<std::type_index> touchedFields;
    for (const auto& spec : specs) {
        if (!spec.access) {
            for (const auto& r : spec.barrierReads) touchedFields.insert(r.field);
            for (const auto& r : spec.publishReads) touchedFields.insert(r.field);
            continue;
        }
        for (const auto& r : spec.access->reads) touchedFields.insert(r.field);
        for (const auto& w : spec.access->writes) touchedFields.insert(w.field);
        for (const uint32_t part : activeParts) {
            const uint32_t dev = part < spec.partDevices.size() ? spec.partDevices[part] : 0u;
            for (const auto& w : spec.access->writes) lastWriterDev[{w.field, part}] = dev;
        }
    }
    std::vector<uint32_t> allDevices(deviceCount);
    std::iota(allDevices.begin(), allDevices.end(), 0u);
    for (const auto& field : touchedFields) {
        for (const uint32_t part : activeParts) {
            const FieldPartKey key{field, part};
            if (const auto it = lastWriterDev.find(key); it != lastWriterDev.end())
                ctx.resident.emplace(key, std::vector<uint32_t>{it->second});
            else
                ctx.resident.emplace(key, allDevices);
        }
    }

    const Program prog = build(specs, parts, ctx);
    const size_t n = prog.instructions.size();
    std::vector<double> instFinish(n, 0.0);
    std::vector<double> devFree(deviceCount, 0.0);
    double copyFree = 0.0;
    double makespan = 0.0;

    for (size_t k = 0; k < n; ++k) {
        const auto& inst = prog.instructions[k];
        double ready = 0.0;
        for (const uint32_t dep : inst.after) ready = std::max(ready, instFinish[dep]);

        if (inst.kind == InstructionKind::Run) {
            if (inst.device >= deviceCount) return profile;
            const double dur = stageCostUs(inst.stage, inst.part, inst.device);
            if (!std::isfinite(dur) || dur < 0.0) return profile;
            const double start = std::max(ready, devFree[inst.device]);
            const double fin = start + dur;
            devFree[inst.device] = fin;
            profile.deviceLoadUs[inst.device] += dur;
            instFinish[k] = fin;
        } else if (inst.kind == InstructionKind::Copy) {
            const uint64_t bytes = (inst.copyField && fieldBytes.contains(inst.copyField->field))
                                       ? fieldBytes.at(inst.copyField->field)
                                       : 0;
            const double dur =
                (inst.fromDevice == inst.device || !transferUs) ? 0.0 : transferUs(inst.fromDevice, inst.device, bytes);
            const double start = std::max(ready, copyFree);
            const double fin = start + dur;
            copyFree = fin;
            instFinish[k] = fin;
        } else {
            instFinish[k] = ready;
        }
        makespan = std::max(makespan, instFinish[k]);
    }
    profile.makespanUs = makespan;
    return profile;
}

double
evaluateSteadyStateMakespan(std::span<const StageBuildSpec> specs, size_t parts,
                            const std::vector<uint32_t>& activeParts, uint32_t deviceCount,
                            const std::function<double(uint32_t stage, uint32_t part, uint32_t device)>& stageCostUs,
                            const std::map<std::type_index, uint64_t>& fieldBytes, const TransferCostFn& transferUs) {
    return evaluateSteadyStateProfile(specs, parts, activeParts, deviceCount, stageCostUs, fieldBytes, transferUs)
        .makespanUs;
}

std::vector<PlacementRule> rulesFromAssignment(std::span<const std::string> stageNames,
                                               std::span<const std::vector<uint32_t>> partDevices,
                                               const std::vector<uint32_t>& activeParts,
                                               std::span<const std::string> deviceNames) {
    if (deviceNames.empty()) return {};
    if (activeParts.empty()) return {{"*", "*", deviceNames[0]}};

    std::vector<uint32_t> sortedParts = activeParts;
    std::ranges::sort(sortedParts);

    std::vector<size_t> counts(deviceNames.size(), 0);
    for (size_t s = 0; s < stageNames.size() && s < partDevices.size(); ++s) {
        if (partDevices[s].empty()) continue;
        for (const uint32_t part : sortedParts) {
            const uint32_t dev = part < partDevices[s].size() ? partDevices[s][part] : 0u;
            if (dev < counts.size()) ++counts[dev];
        }
    }
    uint32_t majDev = 0;
    for (uint32_t d = 1; d < counts.size(); ++d) {
        if (counts[d] > counts[majDev]) majDev = d;
    }

    std::vector<PlacementRule> rules;
    rules.push_back({"*", "*", deviceNames[majDev]});

    for (size_t s = 0; s < stageNames.size() && s < partDevices.size(); ++s) {
        if (partDevices[s].empty()) continue;
        const auto devAt = [&](uint32_t p) { return p < partDevices[s].size() ? partDevices[s][p] : 0u; };
        const uint32_t firstDev = devAt(sortedParts.front());
        bool allSame = true;
        for (const uint32_t p : sortedParts) {
            if (devAt(p) != firstDev) {
                allSame = false;
                break;
            }
        }
        if (allSame) {
            if (firstDev != majDev && firstDev < deviceNames.size())
                rules.push_back({stageNames[s], "*", deviceNames[firstDev]});
            continue;
        }
        size_t i = 0;
        while (i < sortedParts.size()) {
            const uint32_t dev = devAt(sortedParts[i]);
            size_t j = i;
            while (j + 1 < sortedParts.size() && sortedParts[j + 1] == sortedParts[j] + 1 &&
                   devAt(sortedParts[j + 1]) == dev) {
                ++j;
            }
            if (dev != majDev && dev < deviceNames.size())
                rules.push_back({stageNames[s], formatPartSpan(sortedParts[i], sortedParts[j]), deviceNames[dev]});
            i = j + 1;
        }
    }
    return rules;
}

} // namespace Parallel
