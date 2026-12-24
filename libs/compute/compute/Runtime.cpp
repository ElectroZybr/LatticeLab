#include "Runtime.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <set>

#include <transfer/Snapshot.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<Runtime>;

struct SlotKey {
    uint64_t resourceId = 0;
    std::string_view typeKey;
    size_t part = 0;

    auto operator<=>(const SlotKey&) const = default;
};

struct ResolvedArg {
    ArgDesc desc;
    size_t resourceIndex = 0;
    uint64_t resourceId = 0;
    size_t resourcePart = 0; // 0 для 1-частных ресурсов (Table/Buffer/Uniform/SendLists)
    std::string resourceName;
    Transfer::Versions* versions = nullptr;
    Data::Table* table = nullptr;
    Data::Table::FieldId tableField = 0;
    Data::Buffer* buffer = nullptr;
    bool isUniform = false;
    bool isArray = false;
    bool isTensor = false;
    size_t (*arraySize)(const void*) = nullptr;
    bool isExchange = false;
    uint64_t uniformBytes = 0;
    void (*syncHost)(void*, BackendExecutorAPI&) = nullptr;
    void (*markSynced)(void*) = nullptr;
    void* userObj = nullptr;
    size_t slotIndex = 0; // индекс в state->slots
    std::vector<size_t> allSlotIndices;
    std::vector<Transfer::Versions*> allVersions;
    std::vector<size_t> edgeSlotIndices;
    std::vector<Data::ExchangeEdge> edges;
    std::vector<uint64_t*> edgeActualBytes;
    bool inPlaceEligible = false;
};

struct CompiledOp {
    OpInfo info;
    ImplEntry impl;
    BackendExecutorAPI* executor = nullptr;
    std::vector<ResolvedArg> args;
    size_t copySlot = 0;
    bool copyFromInitial = false;
    uint32_t triggerId = UINT32_MAX; // UINT32_MAX = регулярная операция шага
};

struct CompiledTrigger {
    TriggerInfo info;
    Trigger trigger;
    uint32_t parentTrigger = UINT32_MAX;
    std::vector<uint32_t> opIds;
    std::vector<size_t> inputSlots;
    std::vector<bool> inputInitial;
    std::vector<uint32_t> entryDeps;
    bool hasRun = false;
    std::vector<Transfer::Stamp> lastInputStamps;
    std::vector<Transfer::Stamp> pendingStamps;
};

std::string formatTriggerCondition(Trigger t) {
    if (t.kind == Trigger::Kind::OnChange) return "on_change";
    if (t.kind == Trigger::Kind::Every) return "every(" + std::to_string(t.period) + ")";
    return "always";
}

struct SlotState {
    SlotKey key;
    std::string name;
    std::string kind;
    std::string type;
    Transfer::Versions* versions = nullptr;
    Data::Table* table = nullptr;
    Data::Buffer* buffer = nullptr;
    bool isUniform = false;
    size_t (*arraySize)(const void*) = nullptr;
    bool needsInitial = false;
    bool readBeforeWrite = false;
    ReduceOp activeReduce = ReduceOp::None;
    void (*syncHost)(void*, BackendExecutorAPI&) = nullptr;
    void (*markSynced)(void*) = nullptr;
    void* ownerObject = nullptr;
    BackendExecutorAPI* pendingExecutor = nullptr;
    std::optional<Transfer::Snapshot> initial;
    std::optional<Transfer::Snapshot> current;
};

inline double elapsedUs(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) noexcept {
    return std::chrono::duration<double, std::micro>(to - from).count();
}

inline std::string_view kindName(OpKind k) noexcept { return k == OpKind::Copy ? "copy" : "run"; }

std::string shortTypeName(std::string_view raw) {
    if (raw == "float") return "f32";
    if (raw == "double") return "f64";
    if (raw == "unsigned int" || raw == "uint32_t") return "u32";
    if (raw == "int" || raw == "int32_t") return "i32";
    if (raw == "unsigned long" || raw == "unsigned long long" || raw == "uint64_t") return "u64";
    if (raw == "long" || raw == "long long" || raw == "int64_t") return "i64";
    if (raw == "unsigned char" || raw == "uint8_t") return "u8";
    if (raw == "signed char" || raw == "char" || raw == "int8_t") return "i8";
    if (const auto pos = raw.rfind("::"); pos != std::string_view::npos) raw.remove_prefix(pos + 2);
    return std::string(raw);
}

std::string formatSlotType(const Data::Table* table, Data::Table::FieldId field, std::string_view fallback) {
    if (!table) return shortTypeName(fallback);
    const auto& cols = table->schema(field).columns;
    if (cols.empty()) return "bytes";
    const std::string first = shortTypeName(cols.front().type.name);
    const bool uniform =
        std::ranges::all_of(cols, [&](const Data::ColumnSchema& c) { return c.type.name == cols.front().type.name; });
    if (uniform) return cols.size() == 1 ? first : (first + "x" + std::to_string(cols.size()));
    std::string out;
    for (size_t i = 0; i < cols.size(); ++i) {
        if (i > 0) out += ',';
        out += shortTypeName(cols[i].type.name);
    }
    return out;
}

size_t slotRowCount(const SlotState& slot) {
    if (slot.table) return slot.table->rows(slot.key.part);
    if (slot.arraySize && slot.ownerObject) return slot.arraySize(slot.ownerObject);
    if (slot.buffer && !slot.isUniform) return slot.buffer->meta(slot.key.part).owned;
    if (slot.isUniform) return 1;
    return 0;
}

struct FlatGroup {
    uint32_t id = 0; // 1-based; 0 = регулярный шаг
    std::string name;
    Trigger trigger;
    uint32_t parentGroup = 0;
};

struct FlatLeaf {
    std::string path;
    std::shared_ptr<Function> fn;
    uint32_t triggerGroup = 0;
};

void mergeResources(std::vector<BoundResource>& all, const std::vector<BoundResource>& incoming) {
    for (const auto& res : incoming) {
        const auto it = std::ranges::find_if(all, [&](const BoundResource& existing) { return existing.id == res.id; });
        if (it == all.end()) {
            all.push_back(res);
        } else {
            for (size_t i = 0; i < it->slots.size() && i < res.slots.size(); ++i)
                it->slots[i].autoRebalance = it->slots[i].autoRebalance || res.slots[i].autoRebalance;
        }
    }
}

void mergePublications(std::vector<BoundPublication>& all, const std::vector<BoundPublication>& incoming) {
    for (const auto& pub : incoming) {
        if (!pub.publication) continue;
        const auto it = std::ranges::find_if(
            all, [&](const BoundPublication& existing) { return existing.publication == pub.publication; });
        if (it == all.end()) all.push_back(pub);
    }
}

void flattenFunction(const std::string& prefix, const Function& fn, uint32_t activeGroup,
                     std::vector<FlatGroup>& groupsOut, std::vector<FlatLeaf>& out,
                     std::vector<BoundResource>& boundOut, std::vector<BoundPublication>& pubsOut) {
    mergeResources(boundOut, fn.bound);
    mergePublications(pubsOut, fn.publications);
    if (!fn.steps.empty()) {
        for (const auto& step : fn.steps) {
            for (uint32_t r = 0; r < step.repeat; ++r) {
                std::string childPath =
                    step.fn->name.empty() ? prefix : (prefix.empty() ? step.fn->name : (prefix + "/" + step.fn->name));
                if (step.repeat > 1) childPath += "[" + std::to_string(r) + "]";
                uint32_t childGroup = activeGroup;
                if (step.trigger.isConditional()) {
                    childGroup = uint32_t(groupsOut.size() + 1);
                    groupsOut.push_back({.id = childGroup,
                                         .name = childPath.empty() ? step.fn->name : childPath,
                                         .trigger = step.trigger,
                                         .parentGroup = activeGroup});
                }
                flattenFunction(childPath, *step.fn, childGroup, groupsOut, out, boundOut, pubsOut);
            }
        }
        return;
    }
    if (!fn.signature.empty() || !fn.impls.empty()) {
        const std::string leafPath = prefix.empty() ? fn.name : prefix;
        if (activeGroup > 0 && groupsOut[activeGroup - 1].name.empty()) groupsOut[activeGroup - 1].name = leafPath;
        out.push_back({leafPath, std::make_shared<Function>(fn), activeGroup});
    }
}

bool matchImplForDevice(const ImplEntry& impl, const BackendExecutorAPI& exec) {
    return impl.backend == exec.backend() && (exec.capsMask() & impl.requiredCaps) == impl.requiredCaps;
}

std::string lookupOption(const std::unordered_map<std::string, std::string>& map, const std::string& path,
                         const std::string& name, const std::string& opKey, size_t part, const std::string& fallback) {
    const std::string partSuffix = "#" + std::to_string(part);
    if (const auto it = map.find(path + partSuffix); it != map.end()) return it->second;
    if (const auto it = map.find(name + partSuffix); it != map.end()) return it->second;
    if (const auto it = map.find(path); it != map.end()) return it->second;
    if (const auto it = map.find(name); it != map.end()) return it->second;
    if (const auto it = map.find(opKey); it != map.end()) return it->second;
    return fallback;
}

Data::PartMeta resolveArgMeta(const ResolvedArg& a, Data::PartMeta fallback) {
    if (a.table) {
        Data::PartMeta m = a.table->fieldMeta(a.tableField, a.resourcePart);
        // Свежий `Write<Field>` не наследует старый хвост гало предыдущей версии.
        if (a.desc.access == AccessMode::Write) m.total = m.owned;
        return m;
    }
    if (a.buffer && !a.isUniform) return a.buffer->meta(a.resourcePart);
    return fallback;
}

Data::PartMeta computeOpMeta(const CompiledOp& op) {
    for (const auto& a : op.args) {
        if (a.table) return a.table->fieldMeta(a.tableField, a.resourcePart);
    }
    for (const auto& a : op.args) {
        if (a.buffer && !a.isUniform) return a.buffer->meta(a.resourcePart);
    }
    return {};
}

Data::FieldSchema::Header makeTableHeader(const Data::FieldSchema& schema, uint32_t rows) {
    return {rows, uint32_t(schema.capacity), uint32_t(schema.columns.size()), 0, schema.key(), 0};
}

void rebalanceTableField(Data::Table& table, Data::Table::FieldId fid, std::span<const uint32_t> current,
                         std::span<const size_t> targetRows, std::span<const size_t> targetStart, size_t totalRows,
                         BackendExecutorAPI& hostExec, const std::function<void()>& waitAll,
                         const std::function<void()>& serveAll,
                         const std::function<BackendExecutorAPI*(Transfer::DomainId)>& findExec,
                         std::string_view programName) {
    const auto& dstSchema = table.schema(fid);
    const auto schemas = table.schemas(fid);
    std::vector<std::vector<std::byte>> cols(dstSchema.columns.size());
    for (size_t c = 0; c < dstSchema.columns.size(); ++c) cols[c].resize(totalRows * dstSchema.columns[c].type.size);

    auto& hostMem = hostExec.memory();
    std::vector<std::byte> srcBuf;
    size_t rowOff = 0;
    for (const uint32_t p : current) {
        auto& versions = table.field(fid, p);
        const auto snap = versions.source().latest();
        if (!snap) return;
        const auto foundSchema = schemas ? schemas->find(snap->layout().schema) : nullptr;
        const Data::FieldSchema& srcSchema = foundSchema ? *foundSchema : dstSchema;
        srcBuf.resize(srcSchema.bytes());
        if (auto* srcExec = findExec(snap->domain())) {
            if (snap->produced().status() == Transfer::Completion::Status::Pending) srcExec->wait();
            srcExec->readBytes(snap->read(), srcBuf);
        } else {
            auto delivery = versions.read(*snap, hostMem);
            while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
                serveAll();
                hostMem.serve();
            }
            delivery.completion().requireReady();
            hostExec.readBytes(delivery.read(), srcBuf);
        }
        const size_t n = table.rows(p);
        for (size_t c = 0; c < srcSchema.columns.size(); ++c) {
            const size_t elem = srcSchema.columns[c].type.size;
            std::memcpy(cols[c].data() + rowOff * elem, srcBuf.data() + srcSchema.offset(c), n * elem);
        }
        rowOff += n;
    }

    std::vector<std::byte> dstBuf(dstSchema.bytes());
    constexpr size_t kMaxAutoBuffers = 64;
    for (uint32_t p = 0; p < table.count(); ++p) {
        const size_t n = targetRows[p];
        const size_t start = targetStart[p];
        std::fill(dstBuf.begin(), dstBuf.end(), std::byte{0});
        for (size_t c = 0; c < dstSchema.columns.size(); ++c) {
            const size_t elem = dstSchema.columns[c].type.size;
            if (n > 0) std::memcpy(dstBuf.data() + dstSchema.offset(c), cols[c].data() + start * elem, n * elem);
        }
        const auto hdr = makeTableHeader(dstSchema, uint32_t(n));
        std::memcpy(dstBuf.data() + dstSchema.header(), &hdr, sizeof(hdr));
        auto& versions = table.field(fid, p);
        auto lease = versions.write(hostMem);
        if (!lease) {
            waitAll();
            lease = versions.write(hostMem);
        }
        if (!lease) {
            auto limits = versions.limits();
            if (limits.buffers < kMaxAutoBuffers) {
                ++limits.buffers;
                versions.setLimits(limits);
                lease = versions.write(hostMem);
            }
        }
        if (!lease) throw Error("rebalance '{}': no free buffer for field '{}'", programName, table.name(fid));
        hostExec.writeBytes(*lease, dstBuf);
        versions.publish(std::move(*lease));
        versions.trimCache();
        versions.shrinkIdle();
    }
}

void rebalanceTable(Data::Table& table, size_t activeCount, std::string_view programName, BackendExecutorAPI& hostExec,
                    const std::function<void()>& waitAll, const std::function<void()>& serveAll,
                    const std::function<BackendExecutorAPI*(Transfer::DomainId)>& findExec) {
    const size_t totalParts = table.count();
    const size_t targetCount = std::clamp<size_t>(activeCount, 1, totalParts);
    std::vector<uint32_t> target(targetCount);
    std::iota(target.begin(), target.end(), 0u);

    std::vector<uint32_t> current;
    size_t totalRows = 0;
    for (uint32_t p = 0; p < totalParts; ++p) {
        const size_t r = table.rows(p);
        totalRows += r;
        if (r > 0) current.push_back(p);
    }
    if (current == target || totalRows == 0) return;

    waitAll();

    const size_t k = target.size();
    const size_t base = totalRows / k, rem = totalRows % k;
    std::vector<size_t> targetRows(totalParts, 0), targetStart(totalParts, 0);
    size_t cursor = 0, maxTargetRows = 0;
    for (size_t i = 0; i < k; ++i) {
        const uint32_t p = target[i];
        targetStart[p] = cursor;
        targetRows[p] = base + (i < rem ? 1u : 0u);
        cursor += targetRows[p];
        maxTargetRows = std::max(maxTargetRows, targetRows[p]);
    }
    if (maxTargetRows > table.capacity()) table.relayout(std::max(maxTargetRows, table.capacity() * 2));
    for (const auto fid : table.fields())
        rebalanceTableField(table, fid, current, targetRows, targetStart, totalRows, hostExec, waitAll, serveAll,
                            findExec, programName);
    for (uint32_t p = 0; p < totalParts; ++p) table.setRows(p, targetRows[p]);
}

} // namespace

struct Compiled::State {
    uint64_t programId = 0;
    std::string name;
    Runtime* runtime = nullptr;
    std::shared_ptr<const bool> runtimeAlive;
    BackendExecutorAPI* hostExecutor = nullptr;
    Function sourceFn;
    CompileOptions opts;
    bool explicitPlacement = false;
    bool usedRuntimePlacement = false;
    uint64_t placementStamp = 0;
    uint64_t compiledRevision = 0;
    uint64_t stepCount = 0;
    std::vector<BoundResource> resources;
    std::vector<BoundPublication> publications;
    std::vector<SlotState> slots;
    std::vector<CompiledOp> ops;
    std::vector<CompiledTrigger> triggers;
    std::vector<uint32_t> stepOpIndices;
    std::vector<OpInfo> opInfos;
    std::vector<TriggerInfo> triggerInfos;
    std::vector<EdgeInfo> edges;
    std::vector<std::vector<uint32_t>> schedDeps;
    std::vector<bool> feedsGpu;
    std::vector<StageDeviceSupport> stageSupport;
    std::vector<OpTiming> opTimings;
    std::vector<OpTiming> stepTimings;
    std::vector<uint8_t> trigState;
    std::vector<double> trigFireStartUs;
    std::set<BackendExecutorAPI*> touchedExecutors;
    size_t totalParts = 1;
    bool allHost = true;
    bool needInitialTimings = true;
    std::chrono::steady_clock::time_point lastGpuTimingAt{};
    std::chrono::steady_clock::time_point lastIdleTrimAt{};

    struct DeviceFlight {
        std::vector<uint32_t> opIds;
        std::vector<Transfer::ReadLease> pins;
        double batchSubmitStartUs = 0.0;
        bool timed = false;
    };
    std::map<BackendExecutorAPI*, DeviceFlight> flights;

    // Статистика исполнения
    uint64_t inPlaceReuses = 0;
    uint64_t cowFallbacks = 0;
    uint64_t crossDomainCopies = 0;

    // Многоразовые буферы на горячем пути
    struct PendingMerge {
        size_t argIndex = 0;
        ReduceOp op = ReduceOp::None;
        Transfer::Snapshot prevSnap;
        uint64_t dataBytes = 0;
    };
    struct SpanRange {
        size_t argIndex = 0;
        size_t offset = 0;
        size_t count = 0;
    };
    struct PendingEdgeWrite {
        size_t edgeSlot = 0;
        size_t leaseIndex = 0;
    };
    struct PendingWrite {
        Transfer::Versions* versions = nullptr;
        size_t slotIndex = 0;
        ReduceOp reduceOp = ReduceOp::None;
    };

    std::vector<std::optional<Transfer::ReadLease>> readLeases;
    std::vector<std::optional<Transfer::WriteLease>> writeLeases;
    std::vector<ExecArg> execArgs;
    std::vector<Data::PartMeta> initialMetas;
    std::vector<Data::PartMeta> outMetas;
    std::vector<PendingWrite> pendingWrites;
    std::vector<Transfer::ReadLease> allReadLeases;
    std::vector<PartBinding> allPartBindings;
    std::vector<SpanRange> allRanges;
    std::vector<Transfer::ReadLease> edgeReadLeases;
    std::vector<Transfer::WriteLease> edgeWriteLeases;
    std::vector<EdgeBinding> edgeBindings;
    std::vector<SpanRange> edgeRanges;
    std::vector<PendingEdgeWrite> pendingEdgeWrites;
    std::vector<PendingMerge> pendingMerges;
    std::vector<Transfer::Stamp> scratchStamps;

    bool isRuntimeAlive() const noexcept { return runtime && runtimeAlive && *runtimeAlive; }

    void requireRuntimeAlive() const {
        if (!isRuntimeAlive()) throw Error("compiled '{}': owning Compute::Runtime was destroyed", name);
    }

    void checkAlive() const {
        requireRuntimeAlive();
        for (const auto& res : resources) {
            if (!res.isAlive())
                throw Error("compiled '{}': bound resource {} was destroyed before execution", name, res.id);
        }
        for (const auto& pub : publications) {
            if (!pub.isAlive())
                throw Error("compiled '{}': bound Data::Publication was destroyed before execution", name);
        }
    }

    void flushExecutor(BackendExecutorAPI* ex, std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        const auto it = flights.find(ex);
        if (it == flights.end()) return;
        auto& flight = it->second;
        if (flight.opIds.empty() && flight.pins.empty()) return;
        ex->wait();
        const double batchEndUs = elapsedUs(stepStart, std::chrono::steady_clock::now());
        if (flight.timed) {
            if (ex->supportsHardwareTimings()) {
                const auto spans = ex->readTimingBatch();
                if (collectTimings && !spans.empty()) {
                    double maxEnd = 0.0;
                    for (const auto& s : spans) maxEnd = std::max(maxEnd, s.endUs);
                    const double anchor = std::max(0.0, std::min(flight.batchSubmitStartUs, batchEndUs - maxEnd));
                    for (const auto& s : spans) {
                        if (s.opId < opTimings.size())
                            opTimings[s.opId] = {anchor + s.startUs, anchor + s.endUs, s.durUs};
                    }
                }
            } else if (collectTimings && !flight.opIds.empty()) {
                const double span = std::max(0.0, batchEndUs - flight.batchSubmitStartUs);
                const double slice = span / static_cast<double>(flight.opIds.size());
                for (size_t k = 0; k < flight.opIds.size(); ++k) {
                    const double s = flight.batchSubmitStartUs + slice * static_cast<double>(k);
                    if (flight.opIds[k] < opTimings.size()) opTimings[flight.opIds[k]] = {s, s + slice, slice};
                }
            }
            flight.timed = false;
        }
        flight.pins.clear();
        flight.opIds.clear();
        for (auto& slot : slots)
            if (slot.pendingExecutor == ex) slot.pendingExecutor = nullptr;
    }

    void flushAllFlights(std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        for (auto& [ex, _] : flights) flushExecutor(ex, stepStart, collectTimings);
    }

    void releaseTransient() {
        for (auto& [ex, flight] : flights) {
            if (flight.opIds.empty() && flight.pins.empty()) continue;
            ex->wait();
            if (flight.timed && ex->supportsHardwareTimings()) (void)ex->readTimingBatch();
            flight.pins.clear();
            flight.opIds.clear();
            flight.timed = false;
        }
        readLeases.clear();
        writeLeases.clear();
        allReadLeases.clear();
        allPartBindings.clear();
        allRanges.clear();
        edgeReadLeases.clear();
        edgeWriteLeases.clear();
        edgeBindings.clear();
        edgeRanges.clear();
        pendingEdgeWrites.clear();
        pendingMerges.clear();
        pendingWrites.clear();
        for (auto& slot : slots) {
            slot.pendingExecutor = nullptr;
            slot.initial.reset();
            slot.current.reset();
            slot.activeReduce = ReduceOp::None;
        }
    }

    void close() {
        releaseTransient();
        flights.clear();
        ops.clear();
        triggers.clear();
        stepOpIndices.clear();
        schedDeps.clear();
        feedsGpu.clear();
        touchedExecutors.clear();
    }

    void unregister() {
        if (programId != 0 && isRuntimeAlive()) {
            runtime->unregisterProgram(programId);
            programId = 0;
        }
    }

    std::vector<size_t> collectPartRows(size_t parts) const {
        std::vector<size_t> rows(std::max<size_t>(1, parts), 0);
        for (const auto& res : resources) {
            for (const auto& slot : res.slots) {
                if (slot.isExchange) continue;
                if (slot.ownerTable && slot.ownerTable->count() == parts) {
                    for (size_t p = 0; p < parts; ++p) rows[p] = std::max(rows[p], slot.ownerTable->rows(p));
                } else if (slot.ownerBuffer && !slot.isUniform && slot.ownerBuffer->parts() == parts) {
                    for (size_t p = 0; p < parts; ++p)
                        rows[p] = std::max<size_t>(rows[p], slot.ownerBuffer->meta(p).owned);
                }
            }
        }
        return rows;
    }

    size_t compiledParts() const noexcept { return totalParts; }

    std::vector<size_t> collectOpRows() {
        std::vector<size_t> out;
        out.reserve(stepOpIndices.size());
        for (size_t k = 0; k < stepOpIndices.size(); ++k) {
            const auto& op = ops[stepOpIndices[k]];
            const size_t r = op.info.kind == OpKind::Copy ? slotRowCount(slots[op.copySlot]) : computeOpMeta(op).owned;
            opInfos[k].rows = r;
            out.push_back(r);
        }
        return out;
    }

    std::vector<DataInfo> collectDataInfo() const {
        std::vector<DataInfo> out;
        out.reserve(slots.size());
        for (const auto& slot : slots) {
            const auto* ver = slot.versions;
            const auto totalStats = ver ? ver->totalPoolStats() : Transfer::PoolStats{};
            const auto latest = ver ? ver->source().latest() : std::nullopt;
            const uint64_t version = latest ? latest->stamp().version.revision : 0;
            const size_t domains = ver ? ver->activeDomains() : 0;
            const size_t buffers =
                totalStats.allocated >= totalStats.free ? (totalStats.allocated - totalStats.free) : 0;
            out.push_back({.name = slot.name,
                           .kind = slot.kind,
                           .type = slot.type,
                           .part = slot.key.part,
                           .rows = slotRowCount(slot),
                           .version = version,
                           .domains = domains,
                           .buffers = buffers,
                           .memBytes = totalStats.bytes});
        }
        return out;
    }

    void waitCompletion(const Transfer::Completion& completion, Transfer::DomainId sourceDomain,
                        Transfer::DomainAPI& targetMem) {
        if (completion.status() != Transfer::Completion::Status::Pending) return;
        if (auto* srcExec = runtime->executorForDomain(sourceDomain)) {
            srcExec->wait();
            if (completion.status() != Transfer::Completion::Status::Pending) return;
        }
        const bool sameDomain = sourceDomain == targetMem.provider().domain();
        if (!sameDomain && !runtime->hasDomain(sourceDomain)) {
            runtime->serveAll();
            targetMem.serve();
            if (completion.status() == Transfer::Completion::Status::Pending)
                throw Error("compiled '{}': source device domain {} was removed while transfer is pending", name,
                            sourceDomain.value);
            return;
        }
        while (completion.status() == Transfer::Completion::Status::Pending) {
            runtime->serveAll();
            targetMem.serve();
        }
    }

    std::optional<Transfer::WriteLease> acquireWrite(Transfer::Versions& versions, Transfer::DomainAPI& targetMem,
                                                     std::string_view resName,
                                                     std::chrono::steady_clock::time_point stepStart,
                                                     bool collectTimings) {
        constexpr size_t kMaxAutoBuffers = 64;
        auto leased = versions.write(targetMem);
        if (!leased) {
            flushAllFlights(stepStart, collectTimings);
            for (auto* ex : touchedExecutors) ex->wait();
            leased = versions.write(targetMem);
        }
        if (!leased) {
            // Все буферы заняты живыми внешними читателями (Graphics, Input, Gate, TableView):
            // автоматически расширяем пул на +1, не роняя исполнение.
            auto limits = versions.limits();
            if (limits.buffers < kMaxAutoBuffers) {
                ++limits.buffers;
                versions.setLimits(limits);
                leased = versions.write(targetMem);
            }
        }
        if (!leased) throw Error("compiled '{}': no free buffer to write '{}'", name, resName);
        return leased;
    }

    Transfer::ReadLease waitReadSnap(Transfer::Versions& versions, const Transfer::Snapshot& snap,
                                     Transfer::DomainAPI& targetMem, std::chrono::steady_clock::time_point stepStart,
                                     bool collectTimings) {
        if (auto local = versions.find(snap, targetMem)) {
            waitCompletion(local->produced(), local->domain(), targetMem);
            return local->read();
        }
        ++crossDomainCopies;
        auto* srcExec = runtime->executorForDomain(snap.domain());
        auto* dstExec = runtime->executorForDomain(targetMem.provider().domain());
        if (srcExec && dstExec) {
            flushExecutor(srcExec, stepStart, collectTimings);
            if (snap.produced().status() == Transfer::Completion::Status::Pending) srcExec->wait();
            const auto srcRead = snap.read();
            auto dstWrite = acquireWrite(versions, targetMem, "cross-domain", stepStart, collectTimings);
            if (const auto srcBytes = srcExec->mapRead(srcRead); !srcBytes.empty()) {
                dstExec->writeBytes(*dstWrite, srcBytes);
            } else if (const auto dstBytes = dstExec->mapWrite(*dstWrite); !dstBytes.empty()) {
                srcExec->readBytes(srcRead, dstBytes);
            } else {
                std::vector<std::byte> tmp(srcRead.storage().layout().bytes);
                srcExec->readBytes(srcRead, tmp);
                dstExec->writeBytes(*dstWrite, tmp);
            }
            return versions.place(snap, std::move(*dstWrite)).read();
        }
        auto delivery = versions.read(snap, targetMem);
        waitCompletion(delivery.completion(), snap.domain(), targetMem);
        delivery.completion().requireReady();
        return delivery.read();
    }

    std::optional<Transfer::WriteLease> tryAcquireInPlace(SlotState& slot, Transfer::DomainAPI& targetMem) {
        if (!slot.current || slot.current->domain() != targetMem.provider().domain()) return std::nullopt;
        const bool heldByInitial = slot.initial && slot.initial->stamp() == slot.current->stamp();
        if (heldByInitial) return std::nullopt;
        // На GPU предыдущий проход мог ещё не завершиться; ждём, чтобы сохранить in-place и `{.buffers = 1}`.
        waitCompletion(slot.current->produced(), slot.current->domain(), targetMem);
        auto leased = slot.versions->acquireInPlace(slot.current, targetMem);
        if (leased) ++inPlaceReuses;
        return leased;
    }

    void prepareOpBuffers(size_t nArgs) {
        readLeases.clear();
        readLeases.resize(nArgs);
        writeLeases.clear();
        writeLeases.resize(nArgs);
        execArgs.clear();
        execArgs.resize(nArgs);
        initialMetas.clear();
        initialMetas.resize(nArgs);
        outMetas.clear();
        outMetas.resize(nArgs);
        pendingWrites.clear();
        allReadLeases.clear();
        allPartBindings.clear();
        allRanges.clear();
        edgeReadLeases.clear();
        edgeWriteLeases.clear();
        edgeBindings.clear();
        edgeRanges.clear();
        pendingEdgeWrites.clear();
        pendingMerges.clear();
    }

    void prepareReadArg(const CompiledOp& op, size_t i, Transfer::DomainAPI& targetMem,
                        std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        const auto& a = op.args[i];
        auto& execArg = execArgs[i];
        if (a.desc.scope == Scope::Incoming) {
            const size_t offset = edgeBindings.size();
            const size_t count = a.edgeSlotIndices.size();
            edgeReadLeases.reserve(edgeReadLeases.size() + count);
            edgeBindings.reserve(edgeBindings.size() + count);
            for (size_t k = 0; k < count; ++k) {
                auto& eSlot = slots[a.edgeSlotIndices[k]];
                if (!eSlot.current) eSlot.current = eSlot.versions->source().latest();
                if (!eSlot.current)
                    throw Error("compiled '{}': op '{}' reads uninitialized incoming edge {} of '{}'", name,
                                op.info.path, a.edges[k].id, a.resourceName);
                edgeReadLeases.push_back(
                    waitReadSnap(*eSlot.versions, *eSlot.current, targetMem, stepStart, collectTimings));
                const auto& ed = a.edges[k];
                edgeBindings.push_back({.edgeId = ed.id,
                                        .from = ed.from,
                                        .to = ed.to,
                                        .tag = ed.tag,
                                        .actualBytes = a.edgeActualBytes[k]});
            }
            edgeRanges.push_back({.argIndex = i, .offset = offset, .count = count});
            return;
        }
        if (a.desc.scope == Scope::All) {
            const size_t offset = allPartBindings.size();
            const size_t count = a.allSlotIndices.size();
            allReadLeases.reserve(allReadLeases.size() + count);
            allPartBindings.reserve(allPartBindings.size() + count);
            for (size_t p = 0; p < count; ++p) {
                auto& pSlot = slots[a.allSlotIndices[p]];
                if (!pSlot.current) {
                    if (pSlot.needsInitial && !pSlot.initial) pSlot.initial = pSlot.versions->source().latest();
                    pSlot.current = pSlot.needsInitial ? pSlot.initial : pSlot.versions->source().latest();
                }
                if (!pSlot.current)
                    throw Error("compiled '{}': op '{}' reads uninitialized part {} of '{}'", name, op.info.path, p,
                                a.resourceName);
                allReadLeases.push_back(
                    waitReadSnap(*pSlot.versions, *pSlot.current, targetMem, stepStart, collectTimings));
                const Data::PartMeta pm = a.table ? a.table->fieldMeta(a.tableField, pSlot.key.part)
                                                  : (a.buffer ? a.buffer->meta(pSlot.key.part) : Data::PartMeta{});
                allPartBindings.push_back({.readLease = nullptr, .meta = pm});
            }
            allRanges.push_back({.argIndex = i, .offset = offset, .count = count});
            return;
        }
        auto& slot = slots[a.slotIndex];
        std::optional<Transfer::Snapshot> snap;
        if (a.desc.scope == Scope::Initial) {
            if (!slot.initial) slot.initial = slot.versions->source().latest();
            snap = slot.initial;
        } else {
            if (!slot.current) {
                if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
                slot.current = slot.needsInitial ? slot.initial : slot.versions->source().latest();
            }
            snap = slot.current;
        }
        if (!snap)
            throw Error("compiled '{}': op '{}' reads uninitialized resource '{}'", name, op.info.path, a.resourceName);
        readLeases[i].emplace(waitReadSnap(*slot.versions, *snap, targetMem, stepStart, collectTimings));
        execArg.readLease = &(*readLeases[i]);
    }

    void prepareWriteArg(const CompiledOp& op, size_t i, Transfer::DomainAPI& targetMem,
                         std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        const auto& a = op.args[i];
        auto& execArg = execArgs[i];
        if (a.desc.scope == Scope::Outgoing) {
            const size_t offset = edgeBindings.size();
            const size_t count = a.edgeSlotIndices.size();
            edgeWriteLeases.reserve(edgeWriteLeases.size() + count);
            edgeBindings.reserve(edgeBindings.size() + count);
            for (size_t k = 0; k < count; ++k) {
                const size_t es = a.edgeSlotIndices[k];
                auto& eSlot = slots[es];
                auto leased = acquireWrite(*eSlot.versions, targetMem, a.resourceName, stepStart, collectTimings);
                const size_t leaseIdx = edgeWriteLeases.size();
                edgeWriteLeases.push_back(std::move(*leased));
                pendingEdgeWrites.push_back({.edgeSlot = es, .leaseIndex = leaseIdx});
                const auto& ed = a.edges[k];
                edgeBindings.push_back({.edgeId = ed.id,
                                        .from = ed.from,
                                        .to = ed.to,
                                        .tag = ed.tag,
                                        .actualBytes = a.edgeActualBytes[k]});
            }
            edgeRanges.push_back({.argIndex = i, .offset = offset, .count = count});
            return;
        }
        auto& slot = slots[a.slotIndex];
        if (a.desc.access == AccessMode::ReadWrite) {
            if (!slot.current) {
                if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
                slot.current = slot.needsInitial ? slot.initial : slot.versions->source().latest();
            }
            if (!slot.current)
                throw Error("compiled '{}': op '{}' read-writes uninitialized resource '{}'", name, op.info.path,
                            a.resourceName);
            std::optional<Transfer::WriteLease> leased;
            if (a.inPlaceEligible) leased = tryAcquireInPlace(slot, targetMem);
            if (!leased) {
                ++cowFallbacks;
                auto srcLease = waitReadSnap(*slot.versions, *slot.current, targetMem, stepStart, collectTimings);
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName, stepStart, collectTimings);
                readLeases[i].emplace(std::move(srcLease));
                execArg.readLease = &(*readLeases[i]);
            }
            writeLeases[i].emplace(std::move(*leased));
            execArg.writeLease = &(*writeLeases[i]);
            pendingWrites.push_back({.versions = a.versions, .slotIndex = a.slotIndex, .reduceOp = ReduceOp::None});
            return;
        }
        if (a.desc.access == AccessMode::Reduce) {
            if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
            std::optional<Transfer::WriteLease> leased;
            if (slot.activeReduce != ReduceOp::None && slot.activeReduce != a.desc.reduce)
                throw Error("compiled '{}': op '{}' mixes incompatible ReduceOps on '{}'", name, op.info.path,
                            a.resourceName);
            if (slot.activeReduce == ReduceOp::None || !slot.current) {
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName, stepStart, collectTimings);
                execArg.initReduce = a.desc.reduce;
            } else if (slot.current->domain() == targetMem.provider().domain()) {
                leased = tryAcquireInPlace(slot, targetMem);
                if (!leased) {
                    ++cowFallbacks;
                    auto srcLease = waitReadSnap(*slot.versions, *slot.current, targetMem, stepStart, collectTimings);
                    leased = acquireWrite(*slot.versions, targetMem, a.resourceName, stepStart, collectTimings);
                    readLeases[i].emplace(std::move(srcLease));
                    execArg.readLease = &(*readLeases[i]);
                }
            } else {
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName, stepStart, collectTimings);
                execArg.initReduce = a.desc.reduce;
                pendingMerges.push_back(
                    {.argIndex = i, .op = a.desc.reduce, .prevSnap = *slot.current, .dataBytes = execArg.dataBytes});
            }
            writeLeases[i].emplace(std::move(*leased));
            execArg.writeLease = &(*writeLeases[i]);
            pendingWrites.push_back({.versions = a.versions, .slotIndex = a.slotIndex, .reduceOp = a.desc.reduce});
            return;
        }
        if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
        auto leased = acquireWrite(*slot.versions, targetMem, a.resourceName, stepStart, collectTimings);
        writeLeases[i].emplace(std::move(*leased));
        execArg.writeLease = &(*writeLeases[i]);
        pendingWrites.push_back({.versions = a.versions, .slotIndex = a.slotIndex, .reduceOp = ReduceOp::None});
    }

    void executeCopyOp(const CompiledOp& op, std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        auto& slot = slots[op.copySlot];
        if (slot.pendingExecutor) flushExecutor(slot.pendingExecutor, stepStart, collectTimings);
        std::optional<Transfer::Snapshot> snap;
        if (op.copyFromInitial) {
            if (!slot.initial) slot.initial = slot.versions->source().latest();
            snap = slot.initial;
        } else {
            if (!slot.current) {
                if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
                slot.current = slot.needsInitial ? slot.initial : slot.versions->source().latest();
            }
            snap = slot.current;
        }
        if (!snap) return;
        (void)waitReadSnap(*slot.versions, *snap, op.executor->memory(), stepStart, collectTimings);
    }

    bool collectTriggerStamps(const CompiledTrigger& trig, std::vector<Transfer::Stamp>& out) const {
        out.clear();
        out.reserve(trig.inputSlots.size());
        for (size_t k = 0; k < trig.inputSlots.size(); ++k) {
            const auto& slot = slots[trig.inputSlots[k]];
            if (trig.inputInitial[k]) {
                if (slot.initial) {
                    out.push_back(slot.initial->stamp());
                    continue;
                }
            } else if (slot.current) {
                out.push_back(slot.current->stamp());
                continue;
            }
            if (!slot.versions) return false;
            const auto latest = slot.versions->source().latest();
            if (!latest) return false;
            out.push_back(latest->stamp());
        }
        return true;
    }

    bool evaluateTrigger(CompiledTrigger& trig) {
        if (trig.trigger.kind == Trigger::Kind::Every) return (stepCount % trig.trigger.period) == 0;
        if (trig.trigger.kind == Trigger::Kind::OnChange) {
            const bool ok = collectTriggerStamps(trig, scratchStamps);
            if (!trig.hasRun || !ok || scratchStamps != trig.lastInputStamps) {
                trig.pendingStamps = ok ? scratchStamps : std::vector<Transfer::Stamp>{};
                return true;
            }
            return false;
        }
        return true;
    }

    void executeOp(CompiledOp& op, std::chrono::steady_clock::time_point stepStart, bool measureGpu,
                   bool collectTimings) {
        const size_t nArgs = op.args.size();
        prepareOpBuffers(nArgs);
        const Data::PartMeta opMeta = computeOpMeta(op);
        auto& targetMem = op.executor->memory();

        for (size_t i = 0; i < nArgs; ++i) {
            const auto& a = op.args[i];
            auto& execArg = execArgs[i];
            execArg.desc = a.desc;
            execArg.versions = a.versions;
            execArg.resourcePart = a.resourcePart;
            execArg.meta = resolveArgMeta(a, opMeta);
            initialMetas[i] = execArg.meta;
            outMetas[i] = execArg.meta;
            execArg.outMeta =
                (a.table || (a.buffer && !a.isUniform)) && a.desc.access != AccessMode::Read ? &outMetas[i] : nullptr;
            execArg.uniformBytes = a.uniformBytes;
            execArg.dataBytes =
                a.table
                    ? a.table->schema(a.tableField).header()
                    : (a.isUniform ? a.uniformBytes
                                   : (a.buffer ? a.buffer->bytes() : (a.versions ? a.versions->layout().bytes : 0)));
            if (a.table && a.desc.access != AccessMode::Read) {
                execArg.writeTableHeader = true;
                execArg.tableHeader = makeTableHeader(a.table->schema(a.tableField), execArg.meta.total);
            }
            execArg.initReduce = ReduceOp::None;
            execArg.userObj = a.userObj;
        }

        // Двухпроходная подготовка: сначала все `Read`/`All`/`Incoming`, затем `ReadWrite`/`Reduce`/`Write`/`Outgoing`.
        for (size_t i = 0; i < nArgs; ++i) {
            if (op.args[i].desc.access == AccessMode::Read) prepareReadArg(op, i, targetMem, stepStart, collectTimings);
        }
        for (size_t i = 0; i < nArgs; ++i) {
            if (op.args[i].desc.access != AccessMode::Read)
                prepareWriteArg(op, i, targetMem, stepStart, collectTimings);
        }

        for (const auto& range : allRanges) {
            for (size_t k = 0; k < range.count; ++k)
                allPartBindings[range.offset + k].readLease = &allReadLeases[range.offset + k];
            execArgs[range.argIndex].allParts = {allPartBindings.data() + range.offset, range.count};
        }
        size_t readEdgeCursor = 0;
        size_t writeEdgeCursor = 0;
        for (const auto& range : edgeRanges) {
            const bool isOut = op.args[range.argIndex].desc.scope == Scope::Outgoing;
            for (size_t k = 0; k < range.count; ++k) {
                if (isOut)
                    edgeBindings[range.offset + k].writeLease = &edgeWriteLeases[writeEdgeCursor++];
                else
                    edgeBindings[range.offset + k].readLease = &edgeReadLeases[readEdgeCursor++];
            }
            execArgs[range.argIndex].edgeBindings = {edgeBindings.data() + range.offset, range.count};
        }

        const bool asyncDevice = !op.executor->isHost();
        if (asyncDevice) {
            auto& fl = flights[op.executor];
            if (fl.opIds.empty()) fl.batchSubmitStartUs = elapsedUs(stepStart, std::chrono::steady_clock::now());
            if (measureGpu && !fl.timed) {
                if (op.executor->supportsHardwareTimings()) op.executor->beginTimingBatch();
                fl.timed = true;
            }
            op.executor->setNextOpTiming(op.info.id, measureGpu);
        }

        auto completion = op.executor->execute(op.impl, op.info.path, op.info.part, opMeta, execArgs);

        for (size_t i = 0; i < nArgs; ++i) {
            if (!execArgs[i].outMeta || outMetas[i] == initialMetas[i]) continue;
            const auto& a = op.args[i];
            if (a.table)
                a.table->setFieldMeta(a.tableField, a.resourcePart, outMetas[i]);
            else if (a.buffer && !a.isUniform)
                a.buffer->setMeta(a.resourcePart, outMetas[i]);
        }

        auto pinRead = [&](Transfer::ReadLease&& rl) {
            if (asyncDevice)
                flights[op.executor].pins.push_back(std::move(rl));
            else if (completion.status() == Transfer::Completion::Status::Pending)
                rl.releaseAfter(completion);
        };
        for (auto& rl : readLeases) {
            if (rl) pinRead(std::move(*rl));
            rl.reset();
        }
        for (auto& rl : allReadLeases) pinRead(std::move(rl));
        allReadLeases.clear();
        for (auto& rl : edgeReadLeases) pinRead(std::move(rl));
        edgeReadLeases.clear();

        for (const auto& merge : pendingMerges) {
            auto& slot = slots[op.args[merge.argIndex].slotIndex];
            auto prevLease = waitReadSnap(*slot.versions, merge.prevSnap, targetMem, stepStart, collectTimings);
            auto mergeDone =
                op.executor->reduceBuffer(merge.op, prevLease, *writeLeases[merge.argIndex], merge.dataBytes);
            pinRead(std::move(prevLease));
            if (mergeDone.status() == Transfer::Completion::Status::Pending) completion = mergeDone;
        }

        if (asyncDevice) flights[op.executor].opIds.push_back(op.info.id);

        for (const auto& ew : pendingEdgeWrites) {
            auto& eSlot = slots[ew.edgeSlot];
            eSlot.current = eSlot.versions->publish(std::move(edgeWriteLeases[ew.leaseIndex]), completion);
            eSlot.pendingExecutor = asyncDevice ? op.executor : nullptr;
        }
        edgeWriteLeases.clear();

        size_t wi = 0;
        for (size_t i = 0; i < nArgs; ++i) {
            if (!writeLeases[i]) continue;
            const auto& pw = pendingWrites[wi++];
            auto snap = pw.versions->publish(std::move(*writeLeases[i]), completion);
            auto& outSlot = slots[pw.slotIndex];
            outSlot.current = std::move(snap);
            outSlot.activeReduce = pw.reduceOp;
            outSlot.pendingExecutor = asyncDevice ? op.executor : nullptr;
            if (outSlot.markSynced && outSlot.ownerObject) outSlot.markSynced(outSlot.ownerObject);
            writeLeases[i].reset();
        }
    }

    bool opNeedsFlush(const CompiledOp& op) const noexcept {
        if (op.info.kind == OpKind::Copy) return slots[op.copySlot].pendingExecutor != nullptr;
        for (const auto& a : op.args) {
            if (a.desc.scope == Scope::Incoming || a.desc.scope == Scope::Outgoing) {
                for (size_t es : a.edgeSlotIndices)
                    if (slots[es].pendingExecutor && slots[es].pendingExecutor != op.executor) return true;
            } else if (a.desc.scope == Scope::All) {
                for (size_t ps : a.allSlotIndices)
                    if (slots[ps].pendingExecutor && slots[ps].pendingExecutor != op.executor) return true;
            } else if (slots[a.slotIndex].pendingExecutor && slots[a.slotIndex].pendingExecutor != op.executor) {
                return true;
            }
        }
        return false;
    }

    void flushOpDeps(const CompiledOp& op, std::chrono::steady_clock::time_point stepStart, bool collectTimings) {
        if (op.info.kind == OpKind::Copy) {
            if (slots[op.copySlot].pendingExecutor)
                flushExecutor(slots[op.copySlot].pendingExecutor, stepStart, collectTimings);
            return;
        }
        for (const auto& a : op.args) {
            if (a.desc.scope == Scope::Incoming || a.desc.scope == Scope::Outgoing) {
                for (size_t es : a.edgeSlotIndices)
                    if (slots[es].pendingExecutor && slots[es].pendingExecutor != op.executor)
                        flushExecutor(slots[es].pendingExecutor, stepStart, collectTimings);
            } else if (a.desc.scope == Scope::All) {
                for (size_t ps : a.allSlotIndices)
                    if (slots[ps].pendingExecutor && slots[ps].pendingExecutor != op.executor)
                        flushExecutor(slots[ps].pendingExecutor, stepStart, collectTimings);
            } else if (slots[a.slotIndex].pendingExecutor && slots[a.slotIndex].pendingExecutor != op.executor) {
                flushExecutor(slots[a.slotIndex].pendingExecutor, stepStart, collectTimings);
            }
        }
    }

    void runHostStepOp(size_t idx, std::chrono::steady_clock::time_point stepStart, bool measureGpu,
                       bool collectTimings) {
        auto& op = ops[idx];
        flushOpDeps(op, stepStart, collectTimings);
        const double t0 = collectTimings ? elapsedUs(stepStart, std::chrono::steady_clock::now()) : 0.0;
        if (op.info.kind == OpKind::Copy)
            executeCopyOp(op, stepStart, collectTimings);
        else
            executeOp(op, stepStart, measureGpu, collectTimings);
        if (collectTimings) {
            const double t1 = elapsedUs(stepStart, std::chrono::steady_clock::now());
            opTimings[idx] = {t0, t1, std::max(0.0, t1 - t0)};
        }
    }

    void runOverlappedDag(std::chrono::steady_clock::time_point stepStart, bool measureGpu, bool collectTimings) {
        const size_t n = ops.size();
        std::vector<uint8_t> done(n, 0);
        size_t doneCount = 0;
        const auto ready = [&](size_t idx) {
            if (done[idx]) return false;
            const uint32_t tid = ops[idx].triggerId;
            if (tid != UINT32_MAX && trigState[tid] != 1) return false;
            for (const uint32_t dep : schedDeps[idx])
                if (!done[dep]) return false;
            return true;
        };
        const auto isHostOp = [&](const CompiledOp& op) {
            return op.info.kind == OpKind::Copy || op.executor->isHost();
        };

        while (doneCount < n) {
            bool trigProgressed = false;
            for (size_t tid = 0; tid < triggers.size(); ++tid) {
                if (trigState[tid] != 0) continue;
                auto& trig = triggers[tid];
                if (trig.parentTrigger != UINT32_MAX && trigState[trig.parentTrigger] == 0) continue;
                bool depsReady = true;
                for (const uint32_t dep : trig.entryDeps) {
                    if (!done[dep]) {
                        depsReady = false;
                        break;
                    }
                }
                if (!depsReady) continue;
                const bool parentSkipped = trig.parentTrigger != UINT32_MAX && trigState[trig.parentTrigger] == 2;
                if (parentSkipped || !evaluateTrigger(trig)) {
                    trigState[tid] = 2;
                    for (const uint32_t opId : trig.opIds) {
                        if (!done[opId]) {
                            done[opId] = 1;
                            ++doneCount;
                        }
                    }
                } else {
                    trigState[tid] = 1;
                    trigFireStartUs[tid] = elapsedUs(stepStart, std::chrono::steady_clock::now());
                }
                trigProgressed = true;
            }
            if (trigProgressed) continue;

            bool progress = false;
            // 1. Приоритет: CPU-шаги и CPU→GPU копии, питающие GPU (запускаем GPU как можно раньше).
            bool fed = true;
            while (fed) {
                fed = false;
                for (size_t i = 0; i < n; ++i) {
                    if (!ready(i) || !isHostOp(ops[i]) || !feedsGpu[i] || opNeedsFlush(ops[i])) continue;
                    runHostStepOp(i, stepStart, measureGpu, collectTimings);
                    done[i] = 1;
                    ++doneCount;
                    progress = fed = true;
                }
            }
            // 2. Отправляем все готовые GPU-функции пачкой без блокировки.
            bool submitted = true;
            while (submitted) {
                submitted = false;
                for (size_t i = 0; i < n; ++i) {
                    if (!ready(i) || isHostOp(ops[i]) || opNeedsFlush(ops[i])) continue;
                    executeOp(ops[i], stepStart, measureGpu, collectTimings);
                    done[i] = 1;
                    ++doneCount;
                    progress = submitted = true;
                }
            }
            // 3. Пока GPU работает, выполняем независимые CPU-функции и копии параллельно.
            for (size_t i = 0; i < n; ++i) {
                if (!ready(i) || !isHostOp(ops[i]) || opNeedsFlush(ops[i])) continue;
                runHostStepOp(i, stepStart, measureGpu, collectTimings);
                done[i] = 1;
                ++doneCount;
                progress = true;
            }
            if (progress) continue;
            // 4. Независимой работы нет — ждём нужный GPU-поток и исполняем следующий готовый шаг.
            flushAllFlights(stepStart, collectTimings);
            for (size_t i = 0; i < n; ++i) {
                if (!ready(i)) continue;
                if (isHostOp(ops[i]))
                    runHostStepOp(i, stepStart, measureGpu, collectTimings);
                else
                    executeOp(ops[i], stepStart, measureGpu, collectTimings);
                done[i] = 1;
                ++doneCount;
                break;
            }
        }
    }

    bool placementChanged() const noexcept {
        if (explicitPlacement || !isRuntimeAlive() || runtime->placement_.empty()) return false;
        return !usedRuntimePlacement || runtime->placement_.stamp() != placementStamp;
    }

    void stepOnce() {
        requireRuntimeAlive();
        if (placementChanged() || runtime->topologyRevision_ != compiledRevision) runtime->rebuildState(*this);
        checkAlive();

        struct StepGuard {
            State& state;
            ~StepGuard() { state.releaseTransient(); }
        } guard{*this};

        for (auto& slot : slots) {
            if (slot.readBeforeWrite && slot.syncHost && slot.ownerObject)
                slot.syncHost(slot.ownerObject, *hostExecutor);
            slot.pendingExecutor = nullptr;
            slot.initial.reset();
            slot.current.reset();
            slot.activeReduce = ReduceOp::None;
        }

        const auto stepStart = std::chrono::steady_clock::now();
        const bool detailed = runtime->detailedTimings();
        const bool periodicGpu =
            !allHost && (needInitialTimings || (stepStart - lastGpuTimingAt) >= std::chrono::milliseconds(50));
        const bool measureGpu = !allHost && (detailed || periodicGpu);
        needInitialTimings = false;
        if (measureGpu) lastGpuTimingAt = stepStart;
        const bool collectTimings = allHost || measureGpu;
        if (collectTimings) opTimings.assign(ops.size(), OpTiming{});
        trigState.assign(triggers.size(), 0);
        trigFireStartUs.assign(triggers.size(), 0.0);

        if (allHost) {
            double prevUs = 0.0;
            auto resolveHostTrigger = [&](auto& self, uint32_t tid) -> uint8_t {
                if (trigState[tid] != 0) return trigState[tid];
                auto& tr = triggers[tid];
                if (tr.parentTrigger != UINT32_MAX && self(self, tr.parentTrigger) == 2) {
                    trigState[tid] = 2;
                    return 2;
                }
                if (evaluateTrigger(tr)) {
                    trigState[tid] = 1;
                    trigFireStartUs[tid] = prevUs;
                } else {
                    trigState[tid] = 2;
                }
                return trigState[tid];
            };
            for (size_t i = 0; i < ops.size(); ++i) {
                auto& op = ops[i];
                if (op.triggerId != UINT32_MAX && resolveHostTrigger(resolveHostTrigger, op.triggerId) == 2) continue;
                executeOp(op, stepStart, false, true);
                const double nowUs = elapsedUs(stepStart, std::chrono::steady_clock::now());
                opTimings[i] = {prevUs, nowUs, std::max(0.0, nowUs - prevUs)};
                prevUs = nowUs;
            }
        } else {
            runOverlappedDag(stepStart, measureGpu, collectTimings);
            flushAllFlights(stepStart, collectTimings);
        }

        const auto belongsToTrigger = [&](uint32_t opTid, uint32_t targetTid) {
            for (uint32_t cur = opTid; cur != UINT32_MAX; cur = triggers[cur].parentTrigger)
                if (cur == targetTid) return true;
            return false;
        };
        const double afterExecUs = elapsedUs(stepStart, std::chrono::steady_clock::now());
        for (size_t tid = 0; tid < triggers.size(); ++tid) {
            if (trigState[tid] != 1) continue;
            auto& trig = triggers[tid];
            if (trig.trigger.kind == Trigger::Kind::OnChange) {
                trig.lastInputStamps = trig.pendingStamps;
                trig.hasRun = true;
            }
            ++trig.info.fires;
            double dur = 0.0;
            if (collectTimings) {
                for (size_t opId = 0; opId < ops.size() && opId < opTimings.size(); ++opId) {
                    const uint32_t opTid = ops[opId].triggerId;
                    if (opTid != UINT32_MAX && trigState[opTid] == 1 && belongsToTrigger(opTid, uint32_t(tid)))
                        dur += opTimings[opId].durUs;
                }
            }
            if (dur <= 0.0) dur = std::max(0.0, afterExecUs - trigFireStartUs[tid]);
            trig.info.lastUs = dur;
            triggerInfos[tid] = trig.info;
        }

        for (auto& pub : publications) pub.publication->publish();
        const auto stepEnd = std::chrono::steady_clock::now();
        const double stepUs = elapsedUs(stepStart, stepEnd);
        releaseTransient();
        const bool doIdleShrink = (stepEnd - lastIdleTrimAt) >= std::chrono::seconds(2);
        if (doIdleShrink) lastIdleTrimAt = stepEnd;
        for (auto& slot : slots) {
            if (!slot.versions) continue;
            slot.versions->trimCache();
            if (doIdleShrink) slot.versions->shrinkIdle();
        }
        ++stepCount;
        const uint64_t nextStep = stepCount;
        const uint64_t pid = programId;
        auto partRows = collectPartRows(compiledParts());
        auto opRows = collectOpRows();
        auto dataInfo = collectDataInfo();
        stepTimings.clear();
        if (collectTimings) {
            stepTimings.reserve(stepOpIndices.size());
            for (const uint32_t opId : stepOpIndices)
                stepTimings.push_back(opId < opTimings.size() ? opTimings[opId] : OpTiming{});
        }
        std::span<const OpTiming> timingsSpan =
            collectTimings ? std::span<const OpTiming>(stepTimings) : std::span<const OpTiming>{};

        if (pid != 0)
            runtime->recordStepMetrics(pid, nextStep, stepUs, timingsSpan, std::move(partRows), std::move(opRows),
                                       std::move(dataInfo), triggerInfos, inPlaceReuses, cowFallbacks,
                                       crossDomainCopies);
    }
};

Compiled::Compiled() = default;
Compiled::Compiled(std::unique_ptr<State> state) : state_(std::move(state)) {}
Compiled::~Compiled() { close(); }
Compiled::Compiled(Compiled&&) noexcept = default;
Compiled& Compiled::operator=(Compiled&&) noexcept = default;

void Compiled::operator()() {
    if (!state_) throw Error("calling an empty Compiled function");
    state_->stepOnce();
}

void Compiled::run(uint64_t steps) {
    if (!state_) throw Error("calling an empty Compiled function");
    for (uint64_t i = 0; i < steps; ++i) state_->stepOnce();
}

bool Compiled::stale() const noexcept {
    if (!state_ || !state_->isRuntimeAlive()) return false;
    if (state_->placementChanged()) return true;
    return state_->runtime->topologyRevision() != state_->compiledRevision;
}

void Compiled::recompile() {
    if (!state_) throw Error("cannot recompile an empty Compiled function");
    state_->requireRuntimeAlive();
    state_->runtime->rebuildState(*state_);
}

void Compiled::close() {
    if (state_) {
        state_->close();
        state_->unregister();
    }
    state_.reset();
}

const std::string& Compiled::name() const noexcept {
    static const std::string empty;
    return state_ ? state_->name : empty;
}
const std::vector<OpInfo>& Compiled::ops() const noexcept {
    static const std::vector<OpInfo> empty;
    return state_ ? state_->opInfos : empty;
}
const std::vector<TriggerInfo>& Compiled::triggers() const noexcept {
    static const std::vector<TriggerInfo> empty;
    return state_ ? state_->triggerInfos : empty;
}
const std::vector<EdgeInfo>& Compiled::edges() const noexcept {
    static const std::vector<EdgeInfo> empty;
    return state_ ? state_->edges : empty;
}
uint64_t Compiled::inPlaceReuses() const noexcept { return state_ ? state_->inPlaceReuses : 0; }
uint64_t Compiled::cowFallbacks() const noexcept { return state_ ? state_->cowFallbacks : 0; }
uint64_t Compiled::crossDomainCopies() const noexcept { return state_ ? state_->crossDomainCopies : 0; }
uint64_t Compiled::stepCount() const noexcept { return state_ ? state_->stepCount : 0; }

void PlanTables::update(const Compiled& compiled) {
    std::vector<OpRow> nextOps;
    for (const auto& op : compiled.ops())
        nextOps.push_back({compiled.name(), int64_t(op.id), std::string(kindName(op.kind)), op.path, int64_t(op.part),
                           int64_t(op.rows), op.deviceId, op.backend, op.variant, 0.0, 0.0, 0.0});
    std::vector<EdgeRow> nextEdges;
    for (const auto& e : compiled.edges())
        nextEdges.push_back({compiled.name(), e.fromOp == UINT32_MAX ? int64_t{-1} : int64_t(e.fromOp), int64_t(e.toOp),
                             e.resourceName, int64_t(e.part), e.access, int64_t(e.bytes)});
    updateAll(std::move(nextOps), std::move(nextEdges));
}

Runtime::~Runtime() {
    *alive_ = false;
    devices_.clear();
}

void Runtime::addDevice(std::string id, std::unique_ptr<BackendExecutorAPI> executor) {
    if (id.empty() || !executor) throw Error("addDevice requires non-empty id and executor");
    if (std::ranges::any_of(devices_, [&](const DeviceEntry& d) { return d.id == id; }))
        throw Error("device '{}' already registered", id);
    devices_.push_back({std::move(id), std::move(executor)});
    ++topologyRevision_;
    placement_.setAllowedDevices(deviceIds());
}

void Runtime::removeDevice(std::string_view id) {
    const auto erased = std::erase_if(devices_, [&](const DeviceEntry& d) { return d.id == id; });
    if (erased == 0) return;
    ++topologyRevision_;
    placement_.setAllowedDevices(deviceIds());
}

void Runtime::clearDevices() {
    if (devices_.empty()) return;
    devices_.clear();
    ++topologyRevision_;
    placement_.setAllowedDevices({});
}

bool Runtime::hasDevice(std::string_view id) const noexcept {
    return std::ranges::any_of(devices_, [&](const DeviceEntry& d) { return d.id == id; });
}

bool Runtime::hasDomain(Transfer::DomainId id) const noexcept { return executorForDomain(id) != nullptr; }

BackendExecutorAPI* Runtime::executorForDomain(Transfer::DomainId id) const noexcept {
    for (const auto& d : devices_)
        if (d.executor->memory().provider().domain() == id) return d.executor.get();
    return nullptr;
}

std::vector<std::string> Runtime::deviceIds() const {
    std::vector<std::string> ids;
    ids.reserve(devices_.size());
    for (const auto& d : devices_) ids.push_back(d.id);
    return ids;
}

std::vector<DeviceInfo> Runtime::devices() const {
    std::vector<DeviceInfo> out;
    out.reserve(devices_.size());
    for (const auto& d : devices_)
        out.push_back({.id = d.id, .backend = std::string(d.executor->backend()), .host = d.executor->isHost()});
    return out;
}

std::vector<KernelInfo> Runtime::kernels() const {
    std::vector<KernelInfo> out;
    for (const auto& [opKey, entries] : catalog_) {
        std::string mod;
        std::string fn = opKey;
        if (const auto sep = opKey.rfind("::"); sep != std::string::npos) {
            mod = opKey.substr(0, sep);
            fn = opKey.substr(sep + 2);
        }
        for (const auto& e : entries)
            out.push_back({.module = mod, .function = fn, .backend = e.backend, .variant = e.variant});
    }
    std::ranges::sort(out, [](const KernelInfo& a, const KernelInfo& b) {
        if (a.module != b.module) return a.module < b.module;
        if (a.function != b.function) return a.function < b.function;
        if (a.backend != b.backend) return a.backend < b.backend;
        return a.variant < b.variant;
    });
    return out;
}

BackendExecutorAPI& Runtime::device(std::string_view id) {
    for (auto& d : devices_)
        if (d.id == id) return *d.executor;
    throw Error("unknown device '{}'", id);
}

BackendExecutorAPI& Runtime::hostExecutor() {
    for (auto& d : devices_)
        if (d.executor->isHost()) return *d.executor;
    throw Error("Runtime has no host (CPU) device registered");
}

const std::string& Runtime::hostDeviceId() const {
    for (const auto& d : devices_)
        if (d.executor->isHost()) return d.id;
    return devices_.front().id;
}

void Runtime::serveAll() {
    for (auto& d : devices_) d.executor->memory().serve();
}

uint64_t Runtime::topologyRevision() const noexcept { return topologyRevision_; }

std::vector<ProgramSnapshot> Runtime::programs() const {
    std::vector<ProgramSnapshot> out;
    out.reserve(programs_.size());
    for (const auto& [_, snap] : programs_) out.push_back(snap);
    return out;
}

size_t Runtime::programCount() const noexcept { return programs_.size(); }

void Runtime::registerImpl(std::string opKey, ImplEntry entry) {
    if (opKey.empty()) throw Error("registerImpl requires non-empty opKey");
    auto& entries = catalog_[std::move(opKey)];
    for (auto& existing : entries) {
        if (existing.backend == entry.backend && existing.variant == entry.variant) {
            existing = std::move(entry);
            return;
        }
    }
    entries.push_back(std::move(entry));
}

std::vector<ImplEntry> Runtime::implementationsFor(const Function& fn) const {
    std::vector<ImplEntry> all = fn.impls;
    if (const auto it = catalog_.find(fn.opKey); it != catalog_.end()) {
        for (const auto& entry : it->second) {
            if (!fn.signature.empty() && entry.args != fn.signature) continue;
            const bool duplicate = std::ranges::any_of(
                all, [&](const ImplEntry& e) { return e.backend == entry.backend && e.variant == entry.variant; });
            if (!duplicate) all.push_back(entry);
        }
    }
    return all;
}

void Runtime::publishProgramSnapshot(ProgramSnapshot snapshot) {
    const uint64_t id = snapshot.id;
    programs_[id] = std::move(snapshot);
    syncPlanTables();
}

void Runtime::recordStepMetrics(uint64_t programId, uint64_t stepCount, double stepUs,
                                std::span<const OpTiming> opTimings, std::vector<size_t> partRows,
                                std::vector<size_t> opRows, std::vector<DataInfo> data,
                                std::vector<TriggerInfo> triggers, uint64_t inPlaceReuses, uint64_t cowFallbacks,
                                uint64_t crossDomainCopies) {
    const auto it = programs_.find(programId);
    if (it == programs_.end()) return;
    it->second.stepCount = stepCount;
    it->second.lastStepUs = stepUs;
    it->second.hz = stepUs > 0.0 ? (1e6 / stepUs) : 0.0;
    it->second.inPlaceReuses = inPlaceReuses;
    it->second.cowFallbacks = cowFallbacks;
    it->second.crossDomainCopies = crossDomainCopies;
    if (!opTimings.empty()) {
        it->second.opTimings.assign(opTimings.begin(), opTimings.end());
        it->second.opTimingsStep = stepCount;
    }
    for (size_t i = 0; i < it->second.ops.size() && i < opRows.size(); ++i) it->second.ops[i].rows = opRows[i];
    it->second.partRows = std::move(partRows);
    it->second.data = std::move(data);
    it->second.triggers = std::move(triggers);
    syncPlanTables();
}

void Runtime::unregisterProgram(uint64_t programId) {
    if (programs_.erase(programId) > 0) syncPlanTables();
}

void Runtime::syncPlanTables() {
    std::vector<OpRow> nextOps;
    std::vector<EdgeRow> nextEdges;
    for (const auto& [_, prog] : programs_) {
        for (size_t i = 0; i < prog.ops.size(); ++i) {
            const auto& op = prog.ops[i];
            const OpTiming t = i < prog.opTimings.size() ? prog.opTimings[i] : OpTiming{};
            nextOps.push_back({prog.name, int64_t(op.id), std::string(kindName(op.kind)), op.path, int64_t(op.part),
                               int64_t(op.rows), op.deviceId, op.backend, op.variant, t.startUs, t.endUs, t.durUs});
        }
        for (const auto& e : prog.edges)
            nextEdges.push_back({prog.name, e.fromOp == UINT32_MAX ? int64_t{-1} : int64_t(e.fromOp), int64_t(e.toOp),
                                 e.resourceName, int64_t(e.part), e.access, int64_t(e.bytes)});
    }
    planTables_.updateAll(std::move(nextOps), std::move(nextEdges));
}

void Runtime::rebuildState(Compiled::State& state) {
    const uint64_t placementStamp = placement_.stamp();
    const bool usePlacement = !state.explicitPlacement && !placement_.empty();

    size_t parts = 1;
    size_t activeParts = 1;
    std::vector<size_t> partRows;
    {
        if (devices_.empty()) throw Error("compile('{}'): Runtime has no registered devices", state.name);

        struct PrevTriggerState {
            uint64_t fires = 0;
            double lastUs = 0.0;
            bool hasRun = false;
            std::vector<std::pair<SlotKey, bool>> inputKeys;
            std::vector<Transfer::Stamp> lastInputStamps;
        };
        std::map<std::pair<std::string, size_t>, PrevTriggerState> prevTriggerState;
        for (const auto& t : state.triggers) {
            PrevTriggerState ps{.fires = t.info.fires,
                                .lastUs = t.info.lastUs,
                                .hasRun = t.hasRun,
                                .lastInputStamps = t.lastInputStamps};
            ps.inputKeys.reserve(t.inputSlots.size());
            for (size_t k = 0; k < t.inputSlots.size(); ++k)
                ps.inputKeys.emplace_back(state.slots[t.inputSlots[k]].key, t.inputInitial[k]);
            prevTriggerState.emplace(std::pair{t.info.name, t.info.part}, std::move(ps));
        }

        state.close();
        state.publications.clear();
        state.slots.clear();
        state.ops.clear();
        state.triggers.clear();
        state.stepOpIndices.clear();
        state.opInfos.clear();
        state.triggerInfos.clear();
        state.edges.clear();
        state.stageSupport.clear();
        state.touchedExecutors.clear();

        std::vector<FlatGroup> groups;
        std::vector<FlatLeaf> leaves;
        flattenFunction({}, state.sourceFn, 0, groups, leaves, state.resources, state.publications);
        if (leaves.empty()) throw Error("compile('{}'): function has no executable ops", state.name);

        state.hostExecutor = &hostExecutor();
        const std::string hostDevId = hostDeviceId();

        // Автоматическая ребалансировка строк таблиц с `PartitionPolicy::Rebalance` под активные части `Placement`.
        if (usePlacement) {
            std::vector<std::string> stageNames;
            for (const auto& leaf : leaves)
                if (leaf.triggerGroup == 0 && std::ranges::find(stageNames, leaf.fn->name) == stageNames.end())
                    stageNames.push_back(leaf.fn->name);
            if (stageNames.empty()) {
                for (const auto& leaf : leaves)
                    if (std::ranges::find(stageNames, leaf.fn->name) == stageNames.end())
                        stageNames.push_back(leaf.fn->name);
            }
            const auto waitAll = [this] {
                for (auto& d : devices_) d.executor->wait();
            };
            const auto serve = [this] { serveAll(); };
            const auto findExec = [this](Transfer::DomainId dom) { return executorForDomain(dom); };
            for (const auto& res : state.resources) {
                for (const auto& slot : res.slots) {
                    if (slot.autoRebalance && slot.ownerTable && slot.ownerTable->count() > 1) {
                        const size_t wanted =
                            placement_.activePartCount(state.name, stageNames, slot.ownerTable->count());
                        rebalanceTable(*slot.ownerTable, wanted, state.name, *state.hostExecutor, waitAll, serve,
                                       findExec);
                    }
                }
            }
        }

        // Определяем и проверяем согласованность числа частей у всех многочастных не-Exchange ресурсов.
        for (const auto& res : state.resources) {
            for (const auto& slot : res.slots) {
                if (slot.isExchange || slot.parts <= 1) continue;
                if (parts == 1)
                    parts = slot.parts;
                else if (slot.parts != parts)
                    throw Error("compile('{}'): mismatched part counts ({} vs {}) on resource '{}'", state.name, parts,
                                slot.parts, slot.name);
            }
        }
        for (const auto& res : state.resources) {
            for (const auto& slot : res.slots) {
                if (slot.isExchange && slot.parts > parts)
                    throw Error("compile('{}'): Exchange '{}' has {} parts, exceeding compiled part count {}",
                                state.name, slot.name, slot.parts, parts);
            }
        }

        state.totalParts = parts;
        const bool hasExchange = std::ranges::any_of(state.resources, [](const BoundResource& r) {
            return std::ranges::any_of(r.slots, [](const ResourceSlot& s) { return s.isExchange; });
        });
        const auto isPartEmpty = [&](size_t part) {
            if (parts <= 1 || part == 0) return false;
            bool sawTable = false;
            for (const auto& res : state.resources) {
                for (const auto& slot : res.slots) {
                    if (!slot.isExchange && slot.ownerTable && slot.ownerTable->count() == parts) {
                        sawTable = true;
                        if (slot.ownerTable->rows(part) > 0) return false;
                    }
                }
            }
            return sawTable;
        };
        activeParts = parts;
        if (usePlacement && !hasExchange) {
            const size_t minActive = std::max<size_t>(1, std::min(placement_.programParts(state.name), parts));
            while (activeParts > minActive && isPartEmpty(activeParts - 1)) --activeParts;
        }

        std::map<SlotKey, size_t> slotIndexMap;
        const auto ensureSlot = [&](const SlotKey& key, std::string slotName, std::string kind, std::string type,
                                    Transfer::Versions* versions, Data::Table* table, Data::Buffer* buffer,
                                    bool isUniform, size_t (*arraySize)(const void*),
                                    void (*syncHost)(void*, BackendExecutorAPI&), void (*markSynced)(void*),
                                    void* ownerObject) -> size_t {
            if (const auto it = slotIndexMap.find(key); it != slotIndexMap.end()) return it->second;
            const size_t idx = state.slots.size();
            state.slots.push_back({.key = key,
                                   .name = std::move(slotName),
                                   .kind = std::move(kind),
                                   .type = std::move(type),
                                   .versions = versions,
                                   .table = table,
                                   .buffer = buffer,
                                   .isUniform = isUniform,
                                   .arraySize = arraySize,
                                   .syncHost = syncHost,
                                   .markSynced = markSynced,
                                   .ownerObject = ownerObject});
            slotIndexMap.emplace(key, idx);
            return idx;
        };

        const auto findResourceForArg = [&](const ArgDesc& arg,
                                            size_t part) -> std::pair<ResolvedArg, const ResourceSlot*> {
            std::vector<std::pair<ResolvedArg, const ResourceSlot*>> matches;
            for (size_t ri = 0; ri < state.resources.size(); ++ri) {
                const auto& res = state.resources[ri];
                for (const auto& slot : res.slots) {
                    if (arg.scope == Scope::Outgoing || arg.scope == Scope::Incoming) {
                        if (slot.isExchange && slot.typeKey == arg.typeKey) {
                            matches.push_back({{.desc = arg,
                                                .resourceIndex = ri,
                                                .resourceId = res.id,
                                                .resourcePart = part,
                                                .resourceName = std::string(slot.name),
                                                .isExchange = true,
                                                .userObj = slot.ownerObject},
                                               &slot});
                        }
                        continue;
                    }
                    if (slot.isExchange) continue;
                    if (slot.ownerTable) {
                        if (const auto fid = slot.ownerTable->findByTypeKey(arg.typeKey)) {
                            const size_t p = slot.ownerTable->count() == 1 ? 0 : part;
                            matches.push_back({{.desc = arg,
                                                .resourceIndex = ri,
                                                .resourceId = res.id,
                                                .resourcePart = p,
                                                .resourceName = slot.ownerTable->name(*fid),
                                                .versions = &slot.ownerTable->field(*fid, p),
                                                .table = slot.ownerTable,
                                                .tableField = *fid},
                                               &slot});
                        }
                    } else if (slot.typeKey == arg.typeKey) {
                        const size_t p = slot.parts == 1 ? 0 : part;
                        matches.push_back({{.desc = arg,
                                            .resourceIndex = ri,
                                            .resourceId = res.id,
                                            .resourcePart = p,
                                            .resourceName = std::string(slot.name),
                                            .versions = slot.versions.at(p),
                                            .buffer = slot.ownerBuffer,
                                            .isUniform = slot.isUniform,
                                            .isArray = slot.isArray,
                                            .isTensor = slot.isTensor,
                                            .arraySize = slot.arraySize,
                                            .uniformBytes = slot.uniformBytes,
                                            .syncHost = slot.syncHost,
                                            .markSynced = slot.markSynced,
                                            .userObj = slot.ownerObject ? slot.ownerObject : slot.ownerBuffer},
                                           &slot});
                    }
                }
            }
            if (matches.empty())
                throw Error("compile('{}'): no bound resource matches arg '{}' ({})", state.name, arg.typeName,
                            arg.typeKey);
            if (matches.size() > 1) {
                std::string candidates;
                for (size_t i = 0; i < matches.size(); ++i) {
                    if (i > 0) candidates += ", ";
                    candidates +=
                        matches[i].first.resourceName + "(id=" + std::to_string(matches[i].first.resourceId) + ")";
                }
                throw Error("compile('{}'): ambiguous resource for arg '{}': [{}]", state.name, arg.typeName,
                            candidates);
            }
            return matches.front();
        };

        const auto argBytes = [](const ResolvedArg& a) -> uint64_t {
            if (a.table) return a.table->schema(a.tableField).header();
            if (a.isUniform) return a.uniformBytes;
            if (a.buffer) return a.buffer->bytes();
            if (a.versions) return a.versions->layout().bytes;
            return 0;
        };

        const auto pickDeviceImpl = [&](const std::vector<ImplEntry>& candidates, const std::string& devId,
                                        const std::string& variant) -> std::pair<DeviceEntry*, const ImplEntry*> {
            DeviceEntry* chosenDev = nullptr;
            const ImplEntry* chosenImpl = nullptr;
            int bestScore = std::numeric_limits<int>::min();
            for (auto& dev : devices_) {
                if (!devId.empty() && dev.id != devId) continue;
                for (const auto& impl : candidates) {
                    if (!matchImplForDevice(impl, *dev.executor)) continue;
                    if (!variant.empty() && impl.variant != variant) continue;
                    if (!chosenImpl || impl.priority > bestScore) {
                        chosenDev = &dev;
                        chosenImpl = &impl;
                        bestScore = impl.priority;
                    }
                }
            }
            return {chosenDev, chosenImpl};
        };

        const auto& opts = state.opts;
        std::vector<std::vector<ImplEntry>> leafCandidates(leaves.size());
        std::vector<bool> leafMultiPart(leaves.size(), false);
        std::vector<bool> groupMultiPart(groups.size() + 1, false);
        for (size_t li = 0; li < leaves.size(); ++li) {
            const auto& leaf = leaves[li];
            leafCandidates[li] = implementationsFor(*leaf.fn);
            if (leafCandidates[li].empty())
                throw Error("compile('{}'): function '{}' has no implementations", state.name, leaf.path);
            if (activeParts > 1) {
                for (const auto& arg : leaf.fn->signature) {
                    auto [_, srcSlot] = findResourceForArg(arg, 0);
                    if (srcSlot->isExchange || srcSlot->parts > 1) {
                        leafMultiPart[li] = true;
                        for (uint32_t g = leaf.triggerGroup; g > 0; g = groups[g - 1].parentGroup)
                            groupMultiPart[g] = true;
                        break;
                    }
                }
            }
        }
        std::vector<size_t> leafPartCounts(leaves.size(), 1);
        for (size_t li = 0; li < leaves.size(); ++li) {
            const bool multi =
                leaves[li].triggerGroup > 0 ? groupMultiPart[leaves[li].triggerGroup] : leafMultiPart[li];
            leafPartCounts[li] = multi ? activeParts : 1;
        }

        // Определяем устройства потребителей ресурсов в регулярном шаге для авторазмещения триггеров.
        std::map<SlotKey, std::string> consumerDev;
        for (size_t li = 0; li < leaves.size(); ++li) {
            const auto& leaf = leaves[li];
            if (leaf.triggerGroup > 0) continue;
            for (size_t part = 0; part < leafPartCounts[li]; ++part) {
                const std::string devId = usePlacement ? placement_.resolve(state.name, leaf.fn->name, part, hostDevId)
                                                       : lookupOption(opts.deviceByOp, leaf.path, leaf.fn->name,
                                                                      leaf.fn->opKey, part, opts.defaultDevice);
                const std::string variant =
                    lookupOption(opts.variantByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part, opts.defaultVariant);
                auto [chosenDev, chosenImpl] = pickDeviceImpl(leafCandidates[li], devId, variant);
                if (!chosenDev || !chosenImpl) continue;
                for (const auto& arg : leaf.fn->signature) {
                    if (arg.access != AccessMode::Read && arg.access != AccessMode::ReadWrite) continue;
                    if (arg.scope == Scope::Incoming || arg.scope == Scope::Outgoing) continue;
                    auto [resolved, _] = findResourceForArg(arg, part);
                    if (arg.scope == Scope::All) {
                        const size_t totalP =
                            resolved.table ? resolved.table->count() : (resolved.buffer ? resolved.buffer->parts() : 1);
                        const size_t allLimit =
                            (usePlacement && !hasExchange && totalP == parts) ? activeParts : totalP;
                        for (size_t p = 0; p < allLimit; ++p)
                            consumerDev.try_emplace({resolved.resourceId, arg.typeKey, p}, chosenDev->id);
                    } else {
                        consumerDev.try_emplace({resolved.resourceId, arg.typeKey, resolved.resourcePart},
                                                chosenDev->id);
                    }
                }
            }
        }
        std::map<std::pair<uint32_t, size_t>, std::string> groupConsumerDev;
        for (size_t li = 0; li < leaves.size(); ++li) {
            const auto& leaf = leaves[li];
            if (leaf.triggerGroup == 0) continue;
            for (size_t part = 0; part < leafPartCounts[li]; ++part) {
                if (groupConsumerDev.contains({leaf.triggerGroup, part})) continue;
                for (const auto& arg : leaf.fn->signature) {
                    if (arg.access == AccessMode::Read) continue;
                    if (arg.scope == Scope::Incoming || arg.scope == Scope::Outgoing) continue;
                    auto [resolved, _] = findResourceForArg(arg, part);
                    if (const auto it = consumerDev.find({resolved.resourceId, arg.typeKey, resolved.resourcePart});
                        it != consumerDev.end()) {
                        for (uint32_t g = leaf.triggerGroup; g > 0; g = groups[g - 1].parentGroup)
                            groupConsumerDev.try_emplace(std::pair{g, part}, it->second);
                        break;
                    }
                }
            }
        }

        // Создаём экземпляры скомпилированных триггеров `(FlatGroup, part)`.
        std::map<std::pair<uint32_t, size_t>, uint32_t> triggerIdMap;
        for (const auto& grp : groups) {
            const size_t gParts = groupMultiPart[grp.id] ? activeParts : 1;
            for (size_t p = 0; p < gParts; ++p) {
                const uint32_t tid = uint32_t(state.triggers.size());
                uint32_t parentTid = UINT32_MAX;
                if (grp.parentGroup > 0) {
                    const size_t parentPart = groupMultiPart[grp.parentGroup] ? p : 0;
                    if (const auto pit = triggerIdMap.find({grp.parentGroup, parentPart}); pit != triggerIdMap.end())
                        parentTid = pit->second;
                }
                CompiledTrigger ct;
                ct.info = {
                    .id = tid, .name = grp.name, .condition = formatTriggerCondition(grp.trigger), .part = p, .ops = 0};
                if (const auto pit = prevTriggerState.find({grp.name, p}); pit != prevTriggerState.end()) {
                    ct.info.fires = pit->second.fires;
                    ct.info.lastUs = pit->second.lastUs;
                }
                ct.trigger = grp.trigger;
                ct.parentTrigger = parentTid;
                triggerIdMap.emplace(std::pair{grp.id, p}, tid);
                state.triggers.push_back(std::move(ct));
            }
        }

        const auto slotKindOf = [](const ResolvedArg& r) -> std::string {
            if (r.table) return "table";
            if (r.isUniform) return "uniform";
            if (r.isArray) return "array";
            if (r.isTensor) return "tensor";
            return "buffer";
        };
        const auto slotTypeOf = [](const ResolvedArg& r, std::string_view fallback) -> std::string {
            if (r.isArray || r.isTensor) return shortTypeName(r.resourceName);
            return formatSlotType(r.table, r.tableField, fallback);
        };

        std::set<std::string> seenStages;
        std::vector<bool> triggerDevicesSeeded(state.triggers.size(), false);
        for (size_t li = 0; li < leaves.size(); ++li) {
            const auto& leaf = leaves[li];
            const auto& candidates = leafCandidates[li];

            std::vector<std::string> leafSupportedDevs;
            for (const auto& dev : devices_) {
                if (std::ranges::any_of(candidates,
                                        [&](const ImplEntry& impl) { return matchImplForDevice(impl, *dev.executor); }))
                    leafSupportedDevs.push_back(dev.id);
            }
            if (leaf.triggerGroup == 0 && seenStages.insert(leaf.fn->name).second)
                state.stageSupport.push_back({.name = leaf.fn->name, .devices = leafSupportedDevs});

            std::set<std::pair<uint64_t, std::string_view>> leafAllReads;
            std::set<std::pair<uint64_t, std::string_view>> leafWrites;

            for (size_t part = 0; part < leafPartCounts[li]; ++part) {
                const uint32_t tid = leaf.triggerGroup > 0 ? triggerIdMap.at({leaf.triggerGroup, part}) : UINT32_MAX;
                const std::string variant =
                    lookupOption(opts.variantByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part, opts.defaultVariant);
                std::string devId;
                if (tid != UINT32_MAX) {
                    const auto findConsumerDev = [&]() -> std::optional<std::string> {
                        for (uint32_t g = leaf.triggerGroup; g > 0; g = groups[g - 1].parentGroup) {
                            if (const auto cit = groupConsumerDev.find({g, part});
                                cit != groupConsumerDev.end() &&
                                std::ranges::find(leafSupportedDevs, cit->second) != leafSupportedDevs.end())
                                return cit->second;
                        }
                        return std::nullopt;
                    };
                    if (usePlacement) {
                        if (const auto explicitDev = placement_.explicitOpDevice(state.name, leaf.fn->name, part)) {
                            devId = *explicitDev;
                        } else if (const auto colDev = findConsumerDev()) {
                            devId = *colDev;
                        } else {
                            devId = placement_.resolve(state.name, leaf.fn->name, part, hostDevId);
                        }
                    } else {
                        devId = lookupOption(opts.deviceByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part, "");
                        if (devId.empty()) {
                            if (const auto colDev = findConsumerDev())
                                devId = *colDev;
                            else
                                devId = opts.defaultDevice;
                        }
                    }
                    for (uint32_t curTid = tid; curTid != UINT32_MAX; curTid = state.triggers[curTid].parentTrigger) {
                        auto& trigInfo = state.triggers[curTid].info;
                        if (std::ranges::find(trigInfo.stageNames, leaf.fn->name) == trigInfo.stageNames.end())
                            trigInfo.stageNames.push_back(leaf.fn->name);
                        if (!triggerDevicesSeeded[curTid]) {
                            trigInfo.supportedDevices = leafSupportedDevs;
                            triggerDevicesSeeded[curTid] = true;
                        } else {
                            std::erase_if(trigInfo.supportedDevices, [&](const std::string& d) {
                                return std::ranges::find(leafSupportedDevs, d) == leafSupportedDevs.end();
                            });
                        }
                    }
                } else if (usePlacement) {
                    devId = placement_.resolve(state.name, leaf.fn->name, part, hostDevId);
                } else {
                    devId = lookupOption(opts.deviceByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part,
                                         opts.defaultDevice);
                }

                auto [chosenDev, chosenImpl] = pickDeviceImpl(candidates, devId, variant);
                if (!chosenDev || !chosenImpl)
                    throw Error(
                        "compile('{}'): no compatible implementation for '{}' part {} (device='{}', variant='{}')",
                        state.name, leaf.path, part, devId, variant);

                chosenDev->executor->warmup(*chosenImpl, leaf.path);
                state.touchedExecutors.insert(chosenDev->executor.get());

                CompiledOp op;
                op.info = {.id = uint32_t(state.ops.size()),
                           .path = leaf.path,
                           .stageName = leaf.fn->name,
                           .opKey = leaf.fn->opKey,
                           .deviceId = chosenDev->id,
                           .backend = std::string(chosenDev->executor->backend()),
                           .variant = chosenImpl->variant,
                           .part = part};
                op.impl = *chosenImpl;
                op.executor = chosenDev->executor.get();
                op.triggerId = tid;
                op.args.reserve(leaf.fn->signature.size());

                std::set<size_t> opWriteSlots;
                for (size_t argIdx = 0; argIdx < leaf.fn->signature.size(); ++argIdx) {
                    const auto& arg = leaf.fn->signature[argIdx];
                    if (arg.access == AccessMode::Reduce && op.impl.args[argIdx].reduceType != ReduceType::Float32)
                        throw Error("compile('{}'): op '{}' uses Reduce on non-f32 resource '{}'", state.name,
                                    leaf.path, arg.typeName);

                    auto [resolved, srcSlot] = findResourceForArg(arg, part);
                    if (arg.scope == Scope::Outgoing || arg.scope == Scope::Incoming) {
                        const auto& list = arg.scope == Scope::Outgoing
                                               ? (part < srcSlot->outgoingByPart.size() ? srcSlot->outgoingByPart[part]
                                                                                        : std::vector<uint32_t>{})
                                               : (part < srcSlot->incomingByPart.size() ? srcSlot->incomingByPart[part]
                                                                                        : std::vector<uint32_t>{});
                        resolved.edgeSlotIndices.reserve(list.size());
                        resolved.edges.reserve(list.size());
                        resolved.edgeActualBytes.reserve(list.size());
                        for (uint32_t edgeId : list) {
                            const size_t idx =
                                ensureSlot({resolved.resourceId, arg.typeKey, size_t(edgeId)}, resolved.resourceName,
                                           "exchange", shortTypeName(arg.typeName), srcSlot->versions[edgeId], nullptr,
                                           nullptr, false, nullptr, nullptr, nullptr, nullptr);
                            resolved.edgeSlotIndices.push_back(idx);
                            resolved.edges.push_back(srcSlot->exchangeEdges[edgeId]);
                            resolved.edgeActualBytes.push_back(srcSlot->exchangeActualBytes[edgeId]);
                        }
                        if (!resolved.edgeSlotIndices.empty()) resolved.slotIndex = resolved.edgeSlotIndices.front();
                    } else if (arg.scope == Scope::All) {
                        const size_t totalParts =
                            resolved.table ? resolved.table->count() : (resolved.buffer ? resolved.buffer->parts() : 1);
                        if (totalParts == 0)
                            throw Error("compile('{}'): op '{}' reads All<{}> on 0-part resource", state.name,
                                        leaf.path, arg.typeName);
                        const size_t allLimit =
                            (usePlacement && !hasExchange && totalParts == parts) ? activeParts : totalParts;
                        resolved.allSlotIndices.reserve(allLimit);
                        resolved.allVersions.reserve(allLimit);
                        const std::string slotKind = slotKindOf(resolved);
                        const std::string slotType = slotTypeOf(resolved, arg.typeName);
                        for (size_t p = 0; p < allLimit; ++p) {
                            Transfer::Versions* ver = resolved.table ? &resolved.table->field(resolved.tableField, p)
                                                                     : &resolved.buffer->part(p);
                            const size_t idx = ensureSlot({resolved.resourceId, arg.typeKey, p}, resolved.resourceName,
                                                          slotKind, slotType, ver, resolved.table, resolved.buffer,
                                                          resolved.isUniform, resolved.arraySize, resolved.syncHost,
                                                          resolved.markSynced, resolved.userObj);
                            resolved.allSlotIndices.push_back(idx);
                            resolved.allVersions.push_back(ver);
                        }
                        resolved.slotIndex = resolved.allSlotIndices.front();
                        leafAllReads.emplace(resolved.resourceId, arg.typeKey);
                    } else {
                        const std::string slotKind = slotKindOf(resolved);
                        const std::string slotType = slotTypeOf(resolved, arg.typeName);
                        resolved.slotIndex = ensureSlot(
                            {resolved.resourceId, arg.typeKey, resolved.resourcePart}, resolved.resourceName, slotKind,
                            slotType, resolved.versions, resolved.table, resolved.buffer, resolved.isUniform,
                            resolved.arraySize, resolved.syncHost, resolved.markSynced, resolved.userObj);
                        if (arg.access != AccessMode::Read) {
                            if (!opWriteSlots.insert(resolved.slotIndex).second)
                                throw Error("compile('{}'): op '{}' writes resource '{}' more than once", state.name,
                                            leaf.path, resolved.resourceName);
                            leafWrites.emplace(resolved.resourceId, arg.typeKey);
                        }
                    }
                    op.args.push_back(std::move(resolved));
                }
                state.ops.push_back(std::move(op));
            }

            for (const auto& key : leafAllReads) {
                if (leafWrites.contains(key))
                    throw Error("compile('{}'): leaf '{}' cannot both read All<T> and write T on the same resource",
                                state.name, leaf.path);
            }
        }

        std::vector<CompiledOp> rawOps = std::move(state.ops);
        state.ops.clear();
        state.schedDeps.clear();
        std::vector<EdgeInfo> internalEdges;

        for (const auto& op : rawOps)
            for (const auto& a : op.args)
                if (a.desc.scope == Scope::Initial) state.slots[a.slotIndex].needsInitial = true;

        // Вычисляем устройство финального писателя каждого слота за шаг (для межшаговых copy).
        std::vector<std::string> finalWriterDev(state.slots.size());
        for (const auto& op : rawOps) {
            for (const auto& a : op.args) {
                if (a.desc.scope == Scope::Outgoing && a.desc.access == AccessMode::Write) {
                    for (size_t es : a.edgeSlotIndices) finalWriterDev[es] = op.info.deviceId;
                } else if (a.desc.access != AccessMode::Read) {
                    finalWriterDev[a.slotIndex] = op.info.deviceId;
                }
            }
        }

        std::vector<std::optional<uint32_t>> lastWriter(state.slots.size());
        std::vector<std::string> lastWriterDev = finalWriterDev;
        std::vector<bool> alwaysWritten(state.slots.size(), false);
        std::vector<ReduceOp> lastReduce(state.slots.size(), ReduceOp::None);
        std::vector<std::vector<uint32_t>> lastReaders(state.slots.size());
        std::map<std::tuple<size_t, uint32_t, std::string, uint32_t>, uint32_t> copyCache;

        const auto addSchedDep = [&](uint32_t to, uint32_t from) {
            if (from == UINT32_MAX || from == to) return;
            auto& deps = state.schedDeps[to];
            if (std::ranges::find(deps, from) == deps.end()) deps.push_back(from);
        };

        for (auto& op : rawOps) {
            struct DeferredRead {
                size_t slot = 0;
                uint32_t srcOp = UINT32_MAX;
                std::string resName;
                size_t part = 0;
                std::string access;
                uint64_t bytes = 0;
            };
            std::vector<DeferredRead> reads;

            const auto wireRead = [&](size_t s, bool fromInitial, std::string_view resName, size_t part, uint64_t bytes,
                                      std::string_view access) {
                const uint32_t writer = (fromInitial || !lastWriter[s]) ? UINT32_MAX : *lastWriter[s];
                const std::string& srcDev =
                    fromInitial ? finalWriterDev[s] : (lastWriter[s] ? lastWriterDev[s] : finalWriterDev[s]);
                if (!srcDev.empty() && srcDev != op.info.deviceId) {
                    const auto key = std::tuple{s, writer, op.info.deviceId, op.triggerId};
                    uint32_t copyIdx = 0;
                    if (const auto it = copyCache.find(key); it != copyCache.end()) {
                        copyIdx = it->second;
                    } else {
                        copyIdx = uint32_t(state.ops.size());
                        CompiledOp copyOp;
                        copyOp.info = {.id = copyIdx,
                                       .kind = OpKind::Copy,
                                       .path = std::string(resName),
                                       .deviceId = srcDev + " -> " + op.info.deviceId,
                                       .backend = "transfer",
                                       .variant = "copy",
                                       .part = part};
                        copyOp.executor = op.executor;
                        copyOp.copySlot = s;
                        copyOp.copyFromInitial = fromInitial;
                        copyOp.triggerId = op.triggerId;
                        state.ops.push_back(std::move(copyOp));
                        state.schedDeps.emplace_back();
                        internalEdges.push_back({.fromOp = writer,
                                                 .toOp = copyIdx,
                                                 .resourceName = std::string(resName),
                                                 .part = part,
                                                 .access = "r",
                                                 .bytes = bytes});
                        addSchedDep(copyIdx, writer);
                        lastReaders[s].push_back(copyIdx);
                        copyCache.emplace(key, copyIdx);
                    }
                    reads.push_back({s, copyIdx, std::string(resName), part, std::string(access), bytes});
                } else {
                    reads.push_back({s, writer, std::string(resName), part, std::string(access), bytes});
                }
            };

            // 1. Вставляем необходимые `copy`-шаги до самого `run`-шага (топологический порядок!).
            for (auto& a : op.args) {
                const size_t s = a.slotIndex;
                const uint64_t bytes = argBytes(a);
                if (a.desc.scope == Scope::Incoming && a.desc.access == AccessMode::Read) {
                    for (size_t es : a.edgeSlotIndices) wireRead(es, false, a.resourceName, op.info.part, bytes, "r");
                } else if (a.desc.scope == Scope::All && a.desc.access == AccessMode::Read) {
                    for (size_t p = 0; p < a.allSlotIndices.size(); ++p) {
                        const size_t ps = a.allSlotIndices[p];
                        if (!alwaysWritten[ps]) state.slots[ps].readBeforeWrite = true;
                        wireRead(ps, false, a.resourceName, p, bytes, "r");
                    }
                } else if (a.desc.access == AccessMode::Read) {
                    const bool isInitial = a.desc.scope == Scope::Initial;
                    if (isInitial || !alwaysWritten[s]) state.slots[s].readBeforeWrite = true;
                    wireRead(s, isInitial, a.resourceName, op.info.part, bytes, isInitial ? "in" : "r");
                } else if (a.desc.access == AccessMode::ReadWrite) {
                    if (!alwaysWritten[s]) state.slots[s].readBeforeWrite = true;
                    const std::string& srcDev = lastWriter[s] ? lastWriterDev[s] : finalWriterDev[s];
                    const bool sameDev = srcDev.empty() || srcDev == op.info.deviceId;
                    wireRead(s, false, a.resourceName, op.info.part, bytes, "rw");
                    a.inPlaceEligible = opts.allowInPlace && !state.slots[s].needsInitial && sameDev;
                    if (a.inPlaceEligible) op.info.inPlaceEligible = true;
                } else if (a.desc.access == AccessMode::Reduce) {
                    if (lastReduce[s] != ReduceOp::None && lastReduce[s] != a.desc.reduce)
                        throw Error("compile('{}'): op '{}' mixes incompatible ReduceOps on '{}'", state.name,
                                    op.info.path, a.resourceName);
                    if (lastWriter[s]) wireRead(s, false, a.resourceName, op.info.part, bytes, "re");
                }
            }

            // 2. Регистрируем сам `run`-шаг и подключаем его рёбра и зависимости планировщика.
            const uint32_t opIdx = uint32_t(state.ops.size());
            op.info.id = opIdx;
            state.ops.push_back(std::move(op));
            state.schedDeps.emplace_back();
            auto& placed = state.ops[opIdx];

            for (const auto& r : reads) {
                internalEdges.push_back({.fromOp = r.srcOp,
                                         .toOp = opIdx,
                                         .resourceName = r.resName,
                                         .part = r.part,
                                         .access = r.access,
                                         .bytes = r.bytes});
                addSchedDep(opIdx, r.srcOp);
                lastReaders[r.slot].push_back(opIdx);
            }

            for (const auto& a : placed.args) {
                if (a.desc.scope == Scope::Outgoing && a.desc.access == AccessMode::Write) {
                    for (size_t es : a.edgeSlotIndices) {
                        if (lastWriter[es]) addSchedDep(opIdx, *lastWriter[es]);
                        for (uint32_t rd : lastReaders[es]) addSchedDep(opIdx, rd);
                        lastReaders[es].clear();
                        lastWriter[es] = opIdx;
                        lastWriterDev[es] = placed.info.deviceId;
                        if (placed.triggerId == UINT32_MAX) alwaysWritten[es] = true;
                    }
                } else if (a.desc.access != AccessMode::Read) {
                    const size_t s = a.slotIndex;
                    if (lastWriter[s]) addSchedDep(opIdx, *lastWriter[s]);
                    for (uint32_t rd : lastReaders[s]) addSchedDep(opIdx, rd);
                    lastReaders[s].clear();
                    lastWriter[s] = opIdx;
                    lastWriterDev[s] = placed.info.deviceId;
                    lastReduce[s] = a.desc.access == AccessMode::Reduce ? a.desc.reduce : ReduceOp::None;
                    if (placed.triggerId == UINT32_MAX) alwaysWritten[s] = true;
                }
            }
        }

        // Собираем метаданные триггеров (внешние входы, внешние зависимости, устройства).
        const auto belongsToTrigger = [&](uint32_t opTid, uint32_t targetTid) {
            for (uint32_t cur = opTid; cur != UINT32_MAX; cur = state.triggers[cur].parentTrigger)
                if (cur == targetTid) return true;
            return false;
        };
        for (size_t tid = 0; tid < state.triggers.size(); ++tid) {
            auto& trig = state.triggers[tid];
            std::set<size_t> writtenInside;
            std::set<std::pair<size_t, bool>> seenInputs;
            std::set<uint32_t> seenDeps;
            const auto addInput = [&](size_t slotIdx, bool initial) {
                if (!initial && writtenInside.contains(slotIdx)) return;
                if (seenInputs.emplace(slotIdx, initial).second) {
                    trig.inputSlots.push_back(slotIdx);
                    trig.inputInitial.push_back(initial);
                }
            };
            for (uint32_t opId = 0; opId < state.ops.size(); ++opId) {
                const auto& op = state.ops[opId];
                if (!belongsToTrigger(op.triggerId, uint32_t(tid))) continue;
                if (op.triggerId == tid) trig.opIds.push_back(opId);
                for (const uint32_t dep : state.schedDeps[opId]) {
                    if (!belongsToTrigger(state.ops[dep].triggerId, uint32_t(tid)) && seenDeps.insert(dep).second)
                        trig.entryDeps.push_back(dep);
                }
                if (op.info.kind != OpKind::Run) continue;
                ++trig.info.ops;
                if (trig.info.deviceId.empty())
                    trig.info.deviceId = op.info.deviceId;
                else if (trig.info.deviceId != op.info.deviceId)
                    trig.info.deviceId = "mixed";
                for (const auto& a : op.args) {
                    if (a.desc.access == AccessMode::Read || a.desc.access == AccessMode::ReadWrite) {
                        if (a.desc.scope == Scope::Incoming) {
                            for (const size_t es : a.edgeSlotIndices) addInput(es, false);
                        } else if (a.desc.scope == Scope::All) {
                            for (const size_t ps : a.allSlotIndices) addInput(ps, false);
                        } else {
                            addInput(a.slotIndex, a.desc.scope == Scope::Initial);
                        }
                    }
                    if (a.desc.access != AccessMode::Read) {
                        if (a.desc.scope == Scope::Outgoing) {
                            for (const size_t es : a.edgeSlotIndices) writtenInside.insert(es);
                        } else {
                            writtenInside.insert(a.slotIndex);
                        }
                    }
                }
            }
            if (const auto pit = prevTriggerState.find({trig.info.name, trig.info.part});
                pit != prevTriggerState.end() && pit->second.hasRun) {
                std::vector<std::pair<SlotKey, bool>> currKeys;
                currKeys.reserve(trig.inputSlots.size());
                for (size_t k = 0; k < trig.inputSlots.size(); ++k)
                    currKeys.emplace_back(state.slots[trig.inputSlots[k]].key, trig.inputInitial[k]);
                if (currKeys == pit->second.inputKeys) {
                    trig.hasRun = true;
                    trig.lastInputStamps = pit->second.lastInputStamps;
                }
            }
            state.triggerInfos.push_back(trig.info);
        }

        // Строим чистую проекцию регулярного шага (`opInfos`, `edges`) без триггерных операций.
        std::vector<uint32_t> internalToPublic(state.ops.size(), UINT32_MAX);
        for (uint32_t i = 0; i < state.ops.size(); ++i) {
            if (state.ops[i].triggerId != UINT32_MAX) continue;
            const uint32_t pubId = uint32_t(state.stepOpIndices.size());
            internalToPublic[i] = pubId;
            state.stepOpIndices.push_back(i);
            auto info = state.ops[i].info;
            info.id = pubId;
            state.opInfos.push_back(std::move(info));
        }
        for (const auto& e : internalEdges) {
            if (e.toOp >= internalToPublic.size() || internalToPublic[e.toOp] == UINT32_MAX) continue;
            const uint32_t pubFrom = (e.fromOp < internalToPublic.size() && internalToPublic[e.fromOp] != UINT32_MAX)
                                         ? internalToPublic[e.fromOp]
                                         : UINT32_MAX;
            state.edges.push_back({.fromOp = pubFrom,
                                   .toOp = internalToPublic[e.toOp],
                                   .resourceName = e.resourceName,
                                   .part = e.part,
                                   .access = e.access,
                                   .bytes = e.bytes});
        }

        // Вычисляем `feedsGpu` снизу вверх для приоритетного запуска GPU-веток.
        const size_t totalOps = state.ops.size();
        std::vector<std::vector<uint32_t>> succ(totalOps);
        for (uint32_t i = 0; i < totalOps; ++i)
            for (uint32_t dep : state.schedDeps[i]) succ[dep].push_back(i);
        state.feedsGpu.assign(totalOps, false);
        for (size_t i = totalOps; i-- > 0;) {
            bool feeds = state.ops[i].info.kind == OpKind::Run && !state.ops[i].executor->isHost();
            for (uint32_t child : succ[i])
                if (state.feedsGpu[child]) feeds = true;
            state.feedsGpu[i] = feeds;
        }

        state.usedRuntimePlacement = usePlacement;
        state.placementStamp = placementStamp;
        state.compiledRevision = topologyRevision_;
        state.allHost = std::ranges::all_of(state.ops, [](const CompiledOp& op) {
            return op.info.kind == OpKind::Run && op.executor && op.executor->isHost();
        });
        state.needInitialTimings = true;
        state.lastGpuTimingAt = {};
        state.lastIdleTrimAt = {};
        (void)state.collectOpRows();
        partRows = state.collectPartRows(parts);
    }

    if (state.programId != 0) {
        publishProgramSnapshot({.id = state.programId,
                                .name = state.name,
                                .parts = parts,
                                .activeParts = activeParts,
                                .explicitPlacement = state.explicitPlacement,
                                .stepCount = state.stepCount,
                                .inPlaceReuses = state.inPlaceReuses,
                                .cowFallbacks = state.cowFallbacks,
                                .crossDomainCopies = state.crossDomainCopies,
                                .stages = state.stageSupport,
                                .ops = state.opInfos,
                                .triggers = state.triggerInfos,
                                .edges = state.edges,
                                .partRows = std::move(partRows),
                                .data = state.collectDataInfo()});
    }
}

Compiled Runtime::compileImpl(std::string name, const Function& fn, const CompileOptions& opts,
                              std::vector<BoundResource> resources) {
    auto state = std::make_unique<Compiled::State>();
    state->programId = nextProgramId_++;
    state->name = std::move(name);
    state->runtime = this;
    state->runtimeAlive = alive_;
    state->sourceFn = fn;
    state->opts = opts;
    state->explicitPlacement = !opts.deviceByOp.empty() || !opts.defaultDevice.empty();
    state->resources = std::move(resources);
    try {
        rebuildState(*state);
    } catch (...) {
        state->unregister();
        throw;
    }
    return Compiled{std::move(state)};
}

} // namespace Compute
