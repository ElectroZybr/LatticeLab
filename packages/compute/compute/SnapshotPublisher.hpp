#pragma once

#include <Lattice/kernel/Revision.hpp>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <compute/Placement.hpp>
#include <compute/Runtime.hpp>

#include "Policy.hpp"

namespace Compute {

struct PartRow {
    int64_t part = 0;
    int64_t rows = 0;
    bool operator==(const PartRow&) const = default;
};

struct DataRow {
    std::string name;
    std::string kind;
    std::string type;
    int64_t part = 0;
    std::string access;
    int64_t bytes = 0;
    std::string device;
    std::string resident;
    int64_t buffers = 0;
    int64_t inUse = 0;
    int64_t maxBuffers = 0;
    int64_t memBytes = 0;
    bool operator==(const DataRow&) const = default;
};

struct ProgramViewSnapshot {
    std::string name;
    std::string nodeName;
    std::string phase;
    int64_t steps = 0;
    double predictedUs = 0.0;
    double actualUs = 0.0;
    double hz = 0.0;
    int64_t replans = 0;
    int64_t inPlaceReuses = 0;
    int64_t cowFallbacks = 0;
    int64_t crossDomainCopies = 0;
    std::vector<PartRow> parts;
    uint64_t partsStamp = 1;
    std::vector<DataRow> data;
    uint64_t dataStamp = 1;
    std::vector<OpRow> functions;
    uint64_t functionsStamp = 1;
    std::vector<EdgeRow> edges;
    uint64_t edgesStamp = 1;
};

/// Неизменяемый снимок таблиц и программ `Compute` для чтения на host-потоке без мьютексов.
struct TableSnapshot {
    std::vector<DeviceInfo> devices;
    uint64_t devicesStamp = 1;
    std::vector<KernelInfo> kernels;
    uint64_t kernelsStamp = 1;
    std::vector<PlacementRule> placement;
    uint64_t placementStamp = 1;
    std::vector<ProgramViewSnapshot> programs;
    size_t programCount = 0;
};

inline std::string sanitizeProgramNodeName(std::string_view name) {
    std::string out(name);
    for (char& ch : out)
        if (ch == '/' || ch == ':' || ch == ' ') ch = '.';
    return out.empty() ? std::string("program") : out;
}

/// Lock-free публикация снимков таблиц и программ из потока-владельца `Compute` в host-поток.
class SnapshotPublisher final {
public:
    SnapshotPublisher() : host_(std::make_unique<TableSnapshot>()) {}
    ~SnapshotPublisher() { delete pending_.exchange(nullptr, std::memory_order_acq_rel); }
    SnapshotPublisher(const SnapshotPublisher&) = delete;
    SnapshotPublisher& operator=(const SnapshotPublisher&) = delete;

    void publishOnOwner(std::vector<DeviceInfo> devices, std::vector<KernelInfo> kernels,
                        std::span<const ProgramStatus> policyPrograms, const PlacementTable& placement,
                        std::span<const ProgramSnapshot> runtimePrograms,
                        std::span<const std::string> liveProgramNames) {
        bool changed = false;
        changed |= updateStamped(devices_, devicesStamp_, std::move(devices));
        changed |= updateStamped(kernels_, kernelsStamp_, std::move(kernels));
        if (placement.stamp() != placementStamp_) {
            placementStamp_ = placement.stamp();
            changed = true;
        }

        auto nextPrograms = buildProgramViews(runtimePrograms, liveProgramNames, policyPrograms, changed);
        if (!changed) return;

        auto* snap = new TableSnapshot{.devices = devices_,
                                       .devicesStamp = devicesStamp_,
                                       .kernels = kernels_,
                                       .kernelsStamp = kernelsStamp_,
                                       .placement = placement.rules(),
                                       .placementStamp = placementStamp_,
                                       .programs = std::move(nextPrograms),
                                       .programCount = lastProgramOrder_.size()};
        delete pending_.exchange(snap, std::memory_order_acq_rel);
    }

    void resetOwner() {
        devices_.clear();
        ++devicesStamp_;
        kernels_.clear();
        ++kernelsStamp_;
        programCache_.clear();
        lastProgramOrder_.clear();
        placementStamp_ = 0;
    }

    void pullOnHost() {
        auto* fresh = pending_.exchange(nullptr, std::memory_order_acq_rel);
        if (!fresh) return;
        const size_t prevCount = host_->programCount;
        host_.reset(fresh);
        if (prevCount != host_->programCount) programsRevision.bump();
    }

    void resetHost() {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        const size_t prevCount = host_->programCount;
        host_ = std::make_unique<TableSnapshot>();
        if (prevCount != 0) programsRevision.bump();
    }

    const TableSnapshot& current() const noexcept { return *host_; }

    const ProgramViewSnapshot* findProgram(std::string_view nodeName) const noexcept {
        for (const auto& p : host_->programs)
            if (p.nodeName == nodeName) return &p;
        return nullptr;
    }

    Lattice::Revision programsRevision;

private:
    struct Metrics {
        std::string phase;
        int64_t steps = -1, replans = -1, inPlace = -1, cow = -1, copies = -1;
        double predictedUs = -1.0, actualUs = -1.0, hz = -1.0;
        bool operator==(const Metrics&) const = default;
    };

    struct CachedProgram {
        std::vector<PartRow> parts;
        uint64_t partsStamp = 1;
        std::vector<DataRow> data;
        uint64_t dataStamp = 1;
        std::vector<OpRow> functions;
        uint64_t functionsStamp = 1;
        std::vector<EdgeRow> edges;
        uint64_t edgesStamp = 1;
        Metrics metrics;
    };

    template<class T>
    static bool updateStamped(std::vector<T>& dst, uint64_t& stamp, std::vector<T> src) {
        if (src == dst) return false;
        dst = std::move(src);
        ++stamp;
        return true;
    }

    static bool updateMetrics(CachedProgram& c, Metrics next) {
        if (next == c.metrics) return false;
        c.metrics = std::move(next);
        return true;
    }

    static ProgramViewSnapshot buildPendingProgram(const std::string& name, CachedProgram& c, bool& changed) {
        changed |= updateStamped(c.parts, c.partsStamp, {});
        changed |= updateStamped(c.data, c.dataStamp, {});
        changed |= updateStamped(c.functions, c.functionsStamp, {});
        changed |= updateStamped(c.edges, c.edgesStamp, {});
        changed |= updateMetrics(c, Metrics{.phase = "pending",
                                            .steps = 0,
                                            .replans = 0,
                                            .inPlace = 0,
                                            .cow = 0,
                                            .copies = 0,
                                            .predictedUs = 0.0,
                                            .actualUs = 0.0,
                                            .hz = 0.0});
        return {.name = name,
                .nodeName = sanitizeProgramNodeName(name),
                .phase = "pending",
                .partsStamp = c.partsStamp,
                .dataStamp = c.dataStamp,
                .functionsStamp = c.functionsStamp,
                .edgesStamp = c.edgesStamp};
    }

    static ProgramViewSnapshot buildCompiledProgram(const ProgramSnapshot& prog, const ProgramStatus* st,
                                                    CachedProgram& c, bool& changed) {
        std::vector<PartRow> parts;
        parts.reserve(prog.partRows.size());
        for (size_t i = 0; i < prog.partRows.size(); ++i) parts.push_back({int64_t(i), int64_t(prog.partRows[i])});
        changed |= updateStamped(c.parts, c.partsStamp, std::move(parts));

        std::vector<DataRow> data;
        data.reserve(prog.data.size());
        for (const auto& d : prog.data) {
            data.push_back({d.name, d.kind, d.type, int64_t(d.part), d.access, int64_t(d.bytes), d.device, d.resident,
                            int64_t(d.buffers), int64_t(d.inUse), int64_t(d.maxBuffers), int64_t(d.memBytes)});
        }
        changed |= updateStamped(c.data, c.dataStamp, std::move(data));

        std::vector<OpRow> functions;
        functions.reserve(prog.ops.size());
        for (size_t i = 0; i < prog.ops.size(); ++i) {
            const auto& op = prog.ops[i];
            const int64_t rows = op.part < prog.partRows.size() ? int64_t(prog.partRows[op.part]) : 0;
            const OpTiming t = i < prog.opTimings.size() ? prog.opTimings[i] : OpTiming{};
            functions.push_back({prog.name, int64_t(op.id), op.kind == OpKind::Copy ? "copy" : "run", op.path,
                                 int64_t(op.part), rows, op.deviceId, op.backend, op.variant, t.startUs, t.endUs,
                                 t.durUs});
        }
        changed |= updateStamped(c.functions, c.functionsStamp, std::move(functions));

        std::vector<EdgeRow> edges;
        edges.reserve(prog.edges.size());
        for (const auto& e : prog.edges)
            edges.push_back({prog.name, e.fromOp == UINT32_MAX ? int64_t{-1} : int64_t(e.fromOp), int64_t(e.toOp),
                             e.resourceName, int64_t(e.part), int64_t(e.bytes), e.crossDomain});
        changed |= updateStamped(c.edges, c.edgesStamp, std::move(edges));

        Metrics m{.phase = st ? st->phase : std::string("manual"),
                  .steps = int64_t(prog.stepCount),
                  .replans = st ? st->replans : 0,
                  .inPlace = int64_t(prog.inPlaceReuses),
                  .cow = int64_t(prog.cowFallbacks),
                  .copies = int64_t(prog.crossDomainCopies),
                  .predictedUs = st ? st->predictedUs : 0.0,
                  .actualUs = st ? st->actualUs : prog.lastStepUs,
                  .hz = st ? st->hz : prog.hz};
        changed |= updateMetrics(c, m);
        return {.name = prog.name,
                .nodeName = sanitizeProgramNodeName(prog.name),
                .phase = std::move(m.phase),
                .steps = m.steps,
                .predictedUs = m.predictedUs,
                .actualUs = m.actualUs,
                .hz = m.hz,
                .replans = m.replans,
                .inPlaceReuses = m.inPlace,
                .cowFallbacks = m.cow,
                .crossDomainCopies = m.copies,
                .parts = c.parts,
                .partsStamp = c.partsStamp,
                .data = c.data,
                .dataStamp = c.dataStamp,
                .functions = c.functions,
                .functionsStamp = c.functionsStamp,
                .edges = c.edges,
                .edgesStamp = c.edgesStamp};
    }

    std::vector<ProgramViewSnapshot> buildProgramViews(std::span<const ProgramSnapshot> runtimePrograms,
                                                       std::span<const std::string> liveProgramNames,
                                                       std::span<const ProgramStatus> policyPrograms, bool& changed) {
        std::map<std::string_view, const ProgramSnapshot*> progByName;
        for (const auto& p : runtimePrograms) progByName[p.name] = &p;
        std::map<std::string_view, const ProgramStatus*> stByName;
        for (const auto& s : policyPrograms) stByName[s.program] = &s;

        std::map<std::string, CachedProgram> nextCache;
        std::vector<std::string> nextOrder;
        std::vector<ProgramViewSnapshot> out;
        out.reserve(liveProgramNames.size());
        for (const auto& name : liveProgramNames) {
            if (nextCache.contains(name)) continue;
            nextOrder.push_back(name);
            auto& c = nextCache[name];
            if (const auto prev = programCache_.find(name); prev != programCache_.end()) c = std::move(prev->second);
            const auto progIt = progByName.find(name);
            const auto stIt = stByName.find(name);
            if (progIt != progByName.end())
                out.push_back(
                    buildCompiledProgram(*progIt->second, stIt != stByName.end() ? stIt->second : nullptr, c, changed));
            else
                out.push_back(buildPendingProgram(name, c, changed));
        }
        if (nextOrder != lastProgramOrder_) {
            lastProgramOrder_ = std::move(nextOrder);
            changed = true;
        }
        programCache_ = std::move(nextCache);
        return out;
    }

    std::atomic<TableSnapshot*> pending_{nullptr};
    std::unique_ptr<const TableSnapshot> host_;

    std::vector<DeviceInfo> devices_;
    uint64_t devicesStamp_ = 1;
    std::vector<KernelInfo> kernels_;
    uint64_t kernelsStamp_ = 1;
    uint64_t placementStamp_ = 0;
    std::vector<std::string> lastProgramOrder_;
    std::map<std::string, CachedProgram> programCache_;
};

} // namespace Compute
