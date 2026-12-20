#include "Manager.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <topology/Graph.hpp>
#include <utility>

namespace Scheduler {

namespace {

Parallel::StepObservation observationFromSnapshot(const Parallel::SchedulableAPI::Snapshot& snap) {
    return Parallel::StepObservation{
        .partRows = snap.partRows,
        .totalRows = snap.totalRows,
        .deviceNames = snap.deviceNames,
        .stages = snap.stages,
        .fieldBufferBytes = &snap.fieldBufferBytes,
        .program = &snap.program,
        .instructionTimingsUs = snap.instructionTimingsUs,
        .gpuTimingsFresh = snap.gpuTimingsFresh,
    };
}

double snapshotActualUs(const Parallel::SchedulableAPI::Snapshot& snap) {
    const size_t n = std::min(snap.program.instructions.size(), snap.instructionTimingsUs.size());
    if (n == 0) return 0.0;
    std::vector<double> instFinish(n, 0.0);
    std::vector<double> devFree(std::max<size_t>(1, snap.deviceNames.size()), 0.0);
    double copyFree = 0.0;
    double makespan = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const auto& inst = snap.program.instructions[k];
        double ready = 0.0;
        for (const uint32_t dep : inst.after)
            if (dep < n) ready = std::max(ready, instFinish[dep]);
        const double dur = (std::isfinite(snap.instructionTimingsUs[k]) && snap.instructionTimingsUs[k] >= 0.0)
                               ? snap.instructionTimingsUs[k]
                               : 0.0;
        if (inst.kind == Parallel::InstructionKind::Run && inst.device < devFree.size()) {
            const double start = std::max(ready, devFree[inst.device]);
            devFree[inst.device] = instFinish[k] = start + dur;
        } else if (inst.kind == Parallel::InstructionKind::Copy) {
            const double start = std::max(ready, copyFree);
            copyFree = instFinish[k] = start + dur;
        } else {
            instFinish[k] = ready + dur;
        }
        makespan = std::max(makespan, instFinish[k]);
    }
    return makespan;
}

std::string formatPlacementSummary(const Parallel::PlacementTable* table) {
    if (!table) return {};
    const auto rules = table->rules();
    std::string out;
    for (size_t i = 0; i < rules.size(); ++i) {
        if (i > 0) out += "; ";
        if (rules[i].stage == "*" && rules[i].parts == "*")
            out += "*->" + rules[i].device;
        else if (rules[i].parts == "*")
            out += rules[i].stage + "->" + rules[i].device;
        else
            out += std::format("{}[{}]->{}", rules[i].stage, rules[i].parts, rules[i].device);
    }
    return out;
}

/// Образец (latencyUs, invBandwidthUsPerByte) для пары устройств, снятый на host-потоке из TopologyAPI.
struct LinkSample {
    double latencyUs = 0.0;
    double invBwUsPerByte = 0.0;
};

Parallel::TransferCostFn buildTopologyTransferFn(const Topology::TopologyAPI* topology,
                                                 std::span<const std::string> deviceNames) {
    if (!topology || deviceNames.size() < 2) return {};
    constexpr uint64_t kSmallBytes = 4096;
    constexpr uint64_t kLargeBytes = 1048576;
    auto samples = std::make_shared<std::map<std::pair<uint32_t, uint32_t>, LinkSample>>();

    for (uint32_t i = 0; i < deviceNames.size(); ++i) {
        for (uint32_t j = 0; j < deviceNames.size(); ++j) {
            if (i == j) continue;
            const auto tSmall = topology->transferUs(deviceNames[i], deviceNames[j], kSmallBytes);
            const auto tLarge = topology->transferUs(deviceNames[i], deviceNames[j], kLargeBytes);
            if (!tSmall || !tLarge) continue;
            const double invBw = std::max(0.0, (*tLarge - *tSmall) / static_cast<double>(kLargeBytes - kSmallBytes));
            const double lat = std::max(0.0, *tSmall - static_cast<double>(kSmallBytes) * invBw);
            samples->emplace(std::pair{i, j}, LinkSample{.latencyUs = lat, .invBwUsPerByte = invBw});
        }
    }
    if (samples->empty()) return {};

    return [samples = std::move(samples)](uint32_t fromDevice, uint32_t toDevice, uint64_t bytes) -> double {
        if (fromDevice == toDevice || bytes == 0) return 0.0;
        if (const auto it = samples->find({fromDevice, toDevice}); it != samples->end())
            return it->second.latencyUs + static_cast<double>(bytes) * it->second.invBwUsPerByte;
        return Parallel::CostModel::DefaultCopyLatencyUs +
               static_cast<double>(bytes) / Parallel::CostModel::DefaultCopyBytesPerUs;
    };
}

} // namespace

void Manager::setPrograms(std::vector<ProgramRef> programs) {
    std::set<Lattice::NodeId> nextIds;
    for (const auto& ref : programs)
        if (ref.program) nextIds.insert(ref.id);
    for (const auto& prev : programs_) {
        if (prev.program && !nextIds.contains(prev.id)) {
            prev.program->setObserver({});
            prev.program->setWantFreshTimings(false);
        }
    }
    programs_.clear();
    programs_.reserve(programs.size());
    for (auto& ref : programs)
        if (ref.program) programs_.push_back(std::move(ref));
    const size_t prevCount = programCount_.exchange(programs_.size(), std::memory_order_release);
    if (prevCount != programs_.size()) programsRevision.bump();
}

void Manager::close() {
    for (const auto& ref : programs_) {
        if (ref.program) {
            ref.program->setObserver({});
            ref.program->setWantFreshTimings(false);
        }
    }
    programs_.clear();
    entries_.clear();
    topology_ = nullptr;
    policy_ = nullptr;
    if (programCount_.exchange(0, std::memory_order_release) != 0) programsRevision.bump();
}

void Manager::maintain() {
    std::set<Lattice::NodeId> liveIds;
    for (const auto& ref : programs_) liveIds.insert(ref.id);
    std::erase_if(entries_, [&](const auto& item) { return !liveIds.contains(item.first); });

    const Topology::TopologyAPI* topology = topology_;
    PolicyAPI* currentPolicy = policy_;

    const PolicyAPI::Mode mode = currentPolicy ? currentPolicy->mode() : PolicyAPI::Mode::Manual;
    if (mode == PolicyAPI::Mode::Manual) {
        std::vector<ProgramRow> programRows;
        programRows.reserve(programs_.size());
        for (const auto& ref : programs_) {
            auto* sched = ref.program;
            if (!sched) continue;
            if (const auto it = entries_.find(ref.id); it != entries_.end() && it->second.observerAttached) {
                sched->setObserver({});
                sched->setWantFreshTimings(false);
                it->second.observerAttached = false;
            } else if (lastMode_ != PolicyAPI::Mode::Manual) {
                sched->setObserver({});
                sched->setWantFreshTimings(false);
            }

            Parallel::SchedulableAPI::Snapshot snap;
            const double actual = sched->latestSnapshot(snap) ? snapshotActualUs(snap) : 0.0;
            programRows.push_back({.program = ref.path,
                                   .phase = "manual",
                                   .placement = formatPlacementSummary(sched->placementTable()),
                                   .predictedUs = 0.0,
                                   .actualUs = actual,
                                   .replans = 0});
        }
        lastMode_ = PolicyAPI::Mode::Manual;
        programsTable_->update(std::move(programRows));
        modelTable_->update({});
        return;
    }

    auto* heft = dynamic_cast<HeftPolicy*>(currentPolicy);
    if (!heft) return;
    lastMode_ = PolicyAPI::Mode::Heft;
    const uint64_t reprofileEpoch = heft->reprofileEpoch();

    // Step 1: update/create entries, sync policy params and topology transfer model, attach observers.
    for (const auto& ref : programs_) {
        auto* sched = ref.program;
        if (!sched) continue;
        auto& entry = entries_[ref.id];
        entry.path = ref.path;
        if (!entry.planner) {
            entry.planner = std::make_shared<Parallel::HeftPlanner>();
            entry.reprofileEpochSeen = reprofileEpoch;
        }
        entry.planner->warmupSteps = heft->warmupSteps;
        entry.planner->replanInterval = heft->replanInterval;
        entry.planner->hysteresis = heft->hysteresis;
        if (entry.reprofileEpochSeen != reprofileEpoch) {
            entry.planner->reset();
            entry.reprofileEpochSeen = reprofileEpoch;
            entry.lastExternalLoad.clear();
        }

        Parallel::SchedulableAPI::Snapshot snap;
        if (sched->latestSnapshot(snap)) {
            entry.lastSnapshot = std::move(snap);
            entry.hasSnapshot = true;
            if (topology && entry.lastSnapshot.deviceNames != entry.topologyDeviceKey) {
                entry.topologyFn = buildTopologyTransferFn(topology, entry.lastSnapshot.deviceNames);
                entry.topologyDeviceKey = entry.lastSnapshot.deviceNames;
                entry.planner->setTransferCostFn(entry.topologyFn);
            } else if (!topology && !entry.topologyDeviceKey.empty()) {
                entry.topologyDeviceKey.clear();
                entry.topologyFn = {};
                entry.planner->setTransferCostFn({});
            }
        }

        if (!entry.observerAttached) {
            // Seed with the latest pre-attachment snapshot if available so initial probing starts immediately.
            if (entry.hasSnapshot && sched->placementTable()) {
                const auto obs = observationFromSnapshot(entry.lastSnapshot);
                entry.planner->observe(obs, *sched->placementTable());
            }
            sched->setObserver(
                [planner = entry.planner](const Parallel::StepObservation& obs, Parallel::PlacementTable& placement) {
                    planner->observe(obs, placement);
                });
            entry.observerAttached = true;
        }
        sched->setWantFreshTimings(entry.planner->wantsFreshTimings());
    }

    // Step 2: coordinate device load globally across all active programs.
    struct ActiveRef {
        Lattice::NodeId id;
        Parallel::SchedulableAPI* program;
        double predictedUs = 0.0;
        std::string path;
    };
    std::vector<ActiveRef> activeRefs;
    for (const auto& ref : programs_) {
        const auto it = entries_.find(ref.id);
        if (it == entries_.end() || !it->second.hasSnapshot) continue;
        if (it->second.planner->phase() != "active") continue;
        activeRefs.push_back({ref.id, ref.program, it->second.planner->predictedUs(), ref.path});
    }
    std::ranges::sort(activeRefs, [](const ActiveRef& a, const ActiveRef& b) {
        if (a.predictedUs != b.predictedUs) return a.predictedUs > b.predictedUs;
        return a.path < b.path;
    });

    if (activeRefs.size() >= 2) {
        std::vector<double> cumulativeLoad;
        for (const auto& ref : activeRefs) {
            auto* sched = ref.program;
            auto& entry = entries_.at(ref.id);
            const size_t devCount = entry.lastSnapshot.deviceNames.size();
            std::vector<double> ext(devCount, 0.0);
            for (size_t d = 0; d < devCount && d < cumulativeLoad.size(); ++d) ext[d] = cumulativeLoad[d];

            entry.planner->setExternalDeviceLoad(ext);
            if (ext != entry.lastExternalLoad) {
                entry.lastExternalLoad = ext;
                if (sched && sched->placementTable()) {
                    const auto obs = observationFromSnapshot(entry.lastSnapshot);
                    (void)entry.planner->replanIfReady(obs, *sched->placementTable());
                    sched->setWantFreshTimings(entry.planner->wantsFreshTimings());
                }
            }

            const auto load = entry.planner->currentDeviceLoadUs();
            if (cumulativeLoad.size() < load.size()) cumulativeLoad.resize(load.size(), 0.0);
            for (size_t d = 0; d < load.size(); ++d) cumulativeLoad[d] += load[d];
        }
    } else {
        for (const auto& ref : programs_) {
            auto it = entries_.find(ref.id);
            if (it == entries_.end()) continue;
            if (!it->second.lastExternalLoad.empty()) {
                it->second.planner->setExternalDeviceLoad({});
                it->second.lastExternalLoad.clear();
            }
        }
    }

    // Step 3: publish transparent read-only tables.
    std::vector<ProgramRow> programRows;
    std::vector<ModelRow> modelRows;
    programRows.reserve(programs_.size());
    for (const auto& ref : programs_) {
        auto* sched = ref.program;
        if (!sched) continue;
        const auto& entry = entries_.at(ref.id);
        double actual = entry.planner->lastActualUs();
        if (actual <= 0.0 && entry.hasSnapshot) actual = snapshotActualUs(entry.lastSnapshot);
        programRows.push_back({.program = ref.path,
                               .phase = entry.planner->phase(),
                               .placement = formatPlacementSummary(sched->placementTable()),
                               .predictedUs = entry.planner->predictedUs(),
                               .actualUs = actual,
                               .replans = entry.planner->replans()});

        for (const auto& st : entry.planner->costSnapshot()) {
            const std::string devName = (entry.hasSnapshot && st.device < entry.lastSnapshot.deviceNames.size())
                                            ? entry.lastSnapshot.deviceNames[st.device]
                                            : std::format("dev{}", st.device);
            modelRows.push_back({.program = ref.path,
                                 .stage = st.stage,
                                 .device = devName,
                                 .rows = static_cast<int64_t>(st.rows),
                                 .us = st.medianUs,
                                 .samples = static_cast<int64_t>(st.samples)});
        }
    }
    programsTable_->update(std::move(programRows));
    modelTable_->update(std::move(modelRows));
}

} // namespace Scheduler
