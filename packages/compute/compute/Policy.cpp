#include "Policy.hpp"

#include <algorithm>
#include <set>

namespace Compute {
namespace {

std::vector<std::string> collectStageNames(const ProgramSnapshot& prog) {
    std::vector<std::string> names;
    names.reserve(prog.stages.size());
    for (const auto& st : prog.stages) names.push_back(st.name);
    return names;
}

} // namespace

void ManualPolicy::tick(const PolicyInput& in, Placement&, PolicyOutput& out) {
    out.wantDetailedTimings = false;
    out.programs.clear();
    out.programs.reserve(in.programs.size());
    std::set<std::string> live;
    for (const auto& prog : in.programs) live.insert(prog.name);
    std::erase_if(entries_, [&](const auto& item) { return !live.contains(item.first); });

    const TransferCostFn xfer = in.transferCost ? *in.transferCost : TransferCostFn{};
    for (const auto& prog : in.programs) {
        auto& entry = entries_[prog.name];
        size_t totalRows = 0;
        for (const size_t r : prog.partRows) totalRows += r;
        entry.model.setTotalRows(totalRows);
        if (prog.opTimings.size() == prog.ops.size() && prog.opTimingsStep != 0 &&
            prog.opTimingsStep != entry.lastTimingsStep) {
            entry.lastTimingsStep = prog.opTimingsStep;
            for (size_t i = 0; i < prog.ops.size(); ++i) {
                const auto& op = prog.ops[i];
                const size_t rows = std::max<size_t>(
                    1, op.rows ? op.rows : (op.part < prog.partRows.size() ? prog.partRows[op.part] : 1));
                const std::string key = op.kind == OpKind::Copy ? ("copy:" + op.path) : op.stageName;
                entry.model.recordStage(key, op.deviceId, rows, prog.opTimings[i].durUs);
            }
        }
        auto sched = scheduleProgram(prog, entry.model, xfer);
        out.programs.push_back({.program = prog.name,
                                .phase = prog.explicitPlacement ? "explicit" : "manual",
                                .predictedUs = sched.makespanUs,
                                .actualUs = prog.lastStepUs,
                                .hz = prog.hz,
                                .replans = 0,
                                .schedule = std::move(sched.spans)});
    }
}

void HeftPolicy::reset() {
    entries_.clear();
    publishModelOnOwner({});
}

void HeftPolicy::tick(const PolicyInput& in, Placement& placement, PolicyOutput& out) {
    std::set<std::string> live;
    for (const auto& p : in.programs)
        if (!p.explicitPlacement) live.insert(p.name);
    std::erase_if(entries_, [&](const auto& item) { return !live.contains(item.first); });

    observePrograms(in, placement);
    replanActivePrograms(in, placement);
    collectOutput(in, out);
}

void HeftPolicy::observePrograms(const PolicyInput& in, Placement& placement) {
    const uint32_t warmup = warmupSteps();
    const uint32_t interval = replanInterval();
    const double hyst = hysteresis();
    const uint64_t epoch = reprofileEpoch_.load(std::memory_order_acquire);
    const TransferCostFn xfer = in.transferCost ? *in.transferCost : TransferCostFn{};

    for (const auto& prog : in.programs) {
        if (prog.explicitPlacement) continue;
        auto& entry = entries_[prog.name];
        const auto stageNames = collectStageNames(prog);
        if (!entry.lastStageNames.empty() && entry.lastStageNames != stageNames) entry.heft.reset();
        entry.lastStageNames = stageNames;
        entry.heft.warmupSteps = warmup;
        entry.heft.replanInterval = interval;
        entry.heft.hysteresis = hyst;
        entry.heft.setTransferCostFn(xfer);
        if (entry.reprofileEpochSeen != epoch) {
            entry.heft.reset();
            entry.reprofileEpochSeen = epoch;
        }
        entry.heft.observe(prog, in.devices, placement);
    }
}

void HeftPolicy::replanActivePrograms(const PolicyInput& in, Placement& placement) {
    std::vector<const ProgramSnapshot*> active;
    for (const auto& prog : in.programs) {
        if (prog.explicitPlacement) continue;
        if (const auto it = entries_.find(prog.name); it != entries_.end() && it->second.heft.phase() == "active")
            active.push_back(&prog);
    }
    if (active.size() < 2) {
        for (const auto& prog : in.programs)
            if (auto it = entries_.find(prog.name); it != entries_.end()) it->second.heft.setExternalLoad({});
        return;
    }
    std::ranges::sort(active, [&](const ProgramSnapshot* a, const ProgramSnapshot* b) {
        const double pa = entries_.at(a->name).heft.predictedUs();
        const double pb = entries_.at(b->name).heft.predictedUs();
        return pa != pb ? pa > pb : a->name < b->name;
    });
    std::map<std::string, double> cumulativeLoad;
    for (const auto* prog : active) {
        auto& entry = entries_.at(prog->name);
        entry.heft.setExternalLoad(cumulativeLoad);
        entry.heft.replanIfReady(*prog, in.devices, placement);
        for (const auto& [dev, load] : entry.heft.deviceLoadUs()) cumulativeLoad[dev] += load;
    }
}

void HeftPolicy::collectOutput(const PolicyInput& in, PolicyOutput& out) {
    out.wantDetailedTimings = false;
    out.programs.clear();
    out.programs.reserve(in.programs.size());
    std::vector<ModelRow> nextModel;
    for (const auto& prog : in.programs) {
        if (prog.explicitPlacement) {
            out.programs.push_back({.program = prog.name,
                                    .phase = "explicit",
                                    .predictedUs = 0.0,
                                    .actualUs = prog.lastStepUs,
                                    .hz = prog.hz,
                                    .replans = 0});
            continue;
        }
        const auto& entry = entries_.at(prog.name);
        out.wantDetailedTimings |= entry.heft.wantsFreshTimings();
        auto sched = entry.heft.schedule(prog);
        out.programs.push_back(
            {.program = prog.name,
             .phase = entry.heft.phase(),
             .predictedUs = entry.heft.predictedUs() > 0.0 ? entry.heft.predictedUs() : sched.makespanUs,
             .actualUs = entry.heft.lastActualUs() > 0.0 ? entry.heft.lastActualUs() : prog.lastStepUs,
             .hz = prog.hz,
             .replans = entry.heft.replans(),
             .schedule = std::move(sched.spans)});
        for (const auto& st : entry.heft.costSnapshot()) {
            nextModel.push_back({.program = prog.name,
                                 .stage = st.stage,
                                 .device = st.device,
                                 .rows = static_cast<int64_t>(st.rows),
                                 .us = st.medianUs,
                                 .samples = static_cast<int64_t>(st.samples)});
        }
    }
    publishModelOnOwner(std::move(nextModel));
}

void HeftPolicy::publishModelOnOwner(std::vector<ModelRow> next) {
    if (next == ownerModel_) return;
    ownerModel_ = std::move(next);
    ++ownerModelStamp_;
    auto* snap = new ModelSnapshot{.rows = ownerModel_, .stamp = ownerModelStamp_};
    delete pendingModel_.exchange(snap, std::memory_order_acq_rel);
}

} // namespace Compute
