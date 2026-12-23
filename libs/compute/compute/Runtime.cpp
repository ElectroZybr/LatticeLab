#include "Runtime.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <set>

#include <transfer/Snapshot.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<Runtime>;

struct SlotKey {
    uint64_t resourceId = 0;
    std::string_view typeKey;
    size_t part = 0;

    friend bool operator<(const SlotKey& a, const SlotKey& b) noexcept {
        if (a.resourceId != b.resourceId) return a.resourceId < b.resourceId;
        if (a.typeKey != b.typeKey) return a.typeKey < b.typeKey;
        return a.part < b.part;
    }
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
};

struct SlotState {
    SlotKey key;
    std::string name;
    Transfer::Versions* versions = nullptr;
    Data::Table* table = nullptr;
    Data::Buffer* buffer = nullptr;
    bool isUniform = false;
    bool needsInitial = false;
    bool readBeforeWrite = false;
    ReduceOp activeReduce = ReduceOp::None;
    void (*syncHost)(void*, BackendExecutorAPI&) = nullptr;
    void (*markSynced)(void*) = nullptr;
    void* ownerObject = nullptr;
    std::optional<Transfer::Snapshot> initial;
    std::optional<Transfer::Snapshot> current;
};

struct FlatLeaf {
    std::string path;
    std::shared_ptr<Function> fn;
    uint64_t every = 1;
};

uint64_t combineEvery(uint64_t a, uint64_t b) {
    if (a == 0 || b == 0) throw Error("Flow::every period must be >= 1");
    if (a > std::numeric_limits<uint64_t>::max() / b) throw Error("Flow::every period overflow");
    return a * b;
}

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

void flattenFunction(const std::string& prefix, const Function& fn, uint64_t parentEvery, std::vector<FlatLeaf>& out,
                     std::vector<BoundResource>& boundOut, std::vector<BoundPublication>& pubsOut) {
    mergeResources(boundOut, fn.bound);
    mergePublications(pubsOut, fn.publications);
    if (!fn.steps.empty()) {
        for (const auto& step : fn.steps) {
            const uint64_t stepEvery = combineEvery(parentEvery, step.every);
            for (uint32_t r = 0; r < step.repeat; ++r) {
                std::string childPath = prefix.empty() ? step.fn->name : (prefix + "/" + step.fn->name);
                if (step.repeat > 1) childPath += "[" + std::to_string(r) + "]";
                flattenFunction(childPath, *step.fn, stepEvery, out, boundOut, pubsOut);
            }
        }
        return;
    }
    if (!fn.signature.empty() || !fn.impls.empty()) {
        out.push_back({prefix.empty() ? fn.name : prefix, std::make_shared<Function>(fn), parentEvery});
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
                         BackendExecutorAPI& hostExec, const std::function<void()>& serveAll,
                         std::string_view programName) {
    const auto& schema = table.schema(fid);
    std::vector<std::vector<std::byte>> cols(schema.columns.size());
    for (size_t c = 0; c < schema.columns.size(); ++c) cols[c].resize(totalRows * schema.columns[c].type.size);

    auto& hostMem = hostExec.memory();
    std::vector<std::byte> buf(schema.bytes());
    size_t rowOff = 0;
    for (const uint32_t p : current) {
        auto& versions = table.field(fid, p);
        const auto snap = versions.source().latest();
        if (!snap) return;
        auto delivery = versions.read(*snap, hostMem);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
            serveAll();
            hostMem.serve();
        }
        delivery.completion().requireReady();
        hostExec.readBytes(delivery.read(), buf);
        const size_t n = table.rows(p);
        for (size_t c = 0; c < schema.columns.size(); ++c) {
            const size_t elem = schema.columns[c].type.size;
            std::memcpy(cols[c].data() + rowOff * elem, buf.data() + schema.offset(c), n * elem);
        }
        rowOff += n;
    }

    for (uint32_t p = 0; p < table.count(); ++p) {
        const size_t n = targetRows[p];
        const size_t start = targetStart[p];
        std::fill(buf.begin(), buf.end(), std::byte{0});
        for (size_t c = 0; c < schema.columns.size(); ++c) {
            const size_t elem = schema.columns[c].type.size;
            if (n > 0) std::memcpy(buf.data() + schema.offset(c), cols[c].data() + start * elem, n * elem);
        }
        const auto hdr = makeTableHeader(schema, uint32_t(n));
        std::memcpy(buf.data() + schema.header(), &hdr, sizeof(hdr));
        auto& versions = table.field(fid, p);
        auto lease = versions.write(hostMem);
        if (!lease) {
            serveAll();
            hostMem.serve();
            lease = versions.write(hostMem);
        }
        if (!lease) throw Error("rebalance '{}': no free buffer for field '{}'", programName, table.name(fid));
        hostExec.writeBytes(*lease, buf);
        versions.publish(std::move(*lease));
    }
}

void rebalanceTable(Data::Table& table, std::span<const PlacementRule> rules, std::span<const std::string> stageNames,
                    std::string_view programName, BackendExecutorAPI& hostExec, const std::function<void()>& waitAll,
                    const std::function<void()>& serveAll) {
    const size_t totalParts = table.count();
    std::vector<uint32_t> target = Compute::activeParts(rules, stageNames, totalParts, programName);
    std::ranges::sort(target);
    target.erase(std::ranges::unique(target).begin(), target.end());

    std::vector<uint32_t> current;
    size_t totalRows = 0;
    for (uint32_t p = 0; p < totalParts; ++p) {
        const size_t r = table.rows(p);
        totalRows += r;
        if (r > 0) current.push_back(p);
    }
    if (target.empty() || current == target || totalRows == 0) return;

    waitAll();
    serveAll();

    const size_t k = target.size();
    const size_t base = totalRows / k, rem = totalRows % k;
    std::vector<size_t> targetRows(totalParts, 0), targetStart(totalParts, 0);
    size_t cursor = 0;
    for (size_t i = 0; i < k; ++i) {
        const uint32_t p = target[i];
        targetStart[p] = cursor;
        targetRows[p] = base + (i < rem ? 1u : 0u);
        cursor += targetRows[p];
        if (targetRows[p] > table.capacity())
            throw Error("rebalance '{}': part {} needs {} rows, capacity {}", programName, p, targetRows[p],
                        table.capacity());
    }
    for (const auto fid : table.fields())
        rebalanceTableField(table, fid, current, targetRows, targetStart, totalRows, hostExec, serveAll, programName);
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
    std::vector<OpInfo> opInfos;
    std::vector<EdgeInfo> edges;
    std::vector<StageDeviceSupport> stageSupport;
    std::vector<double> opTimings;
    std::set<BackendExecutorAPI*> touchedExecutors;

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

    void releaseTransient() {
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
            slot.initial.reset();
            slot.current.reset();
            slot.activeReduce = ReduceOp::None;
        }
    }

    void close() {
        releaseTransient();
        ops.clear();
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

    size_t compiledParts() const noexcept {
        size_t p = 1;
        for (const auto& op : opInfos) p = std::max(p, op.part + 1);
        return p;
    }

    void waitCompletion(const Transfer::Completion& completion, Transfer::DomainId sourceDomain,
                        Transfer::DomainAPI& targetMem) {
        if (completion.status() != Transfer::Completion::Status::Pending) return;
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

    Transfer::ReadLease waitReadSnap(Transfer::Versions& versions, const Transfer::Snapshot& snap,
                                     Transfer::DomainAPI& targetMem) {
        if (!versions.resident(snap, targetMem)) ++crossDomainCopies;
        auto delivery = versions.read(snap, targetMem);
        waitCompletion(delivery.completion(), snap.domain(), targetMem);
        delivery.completion().requireReady();
        return delivery.read();
    }

    std::optional<Transfer::WriteLease> acquireWrite(Transfer::Versions& versions, Transfer::DomainAPI& targetMem,
                                                     std::string_view resName) {
        auto leased = versions.write(targetMem);
        if (!leased) {
            for (auto* ex : touchedExecutors) ex->wait();
            runtime->serveAll();
            leased = versions.write(targetMem);
        }
        if (!leased) throw Error("compiled '{}': no free buffer to write '{}'", name, resName);
        return leased;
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

    void prepareReadArg(const CompiledOp& op, size_t i, Transfer::DomainAPI& targetMem) {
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
                edgeReadLeases.push_back(waitReadSnap(*eSlot.versions, *eSlot.current, targetMem));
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
                allReadLeases.push_back(waitReadSnap(*pSlot.versions, *pSlot.current, targetMem));
                const Data::PartMeta pm =
                    a.table ? a.table->fieldMeta(a.tableField, p) : (a.buffer ? a.buffer->meta(p) : Data::PartMeta{});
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
        readLeases[i].emplace(waitReadSnap(*slot.versions, *snap, targetMem));
        execArg.readLease = &(*readLeases[i]);
    }

    void prepareWriteArg(const CompiledOp& op, size_t i, Transfer::DomainAPI& targetMem) {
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
                auto leased = acquireWrite(*eSlot.versions, targetMem, a.resourceName);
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
                auto srcLease = waitReadSnap(*slot.versions, *slot.current, targetMem);
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName);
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
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName);
                execArg.initReduce = a.desc.reduce;
            } else if (slot.current->domain() == targetMem.provider().domain()) {
                leased = tryAcquireInPlace(slot, targetMem);
                if (!leased) {
                    ++cowFallbacks;
                    auto srcLease = waitReadSnap(*slot.versions, *slot.current, targetMem);
                    leased = acquireWrite(*slot.versions, targetMem, a.resourceName);
                    readLeases[i].emplace(std::move(srcLease));
                    execArg.readLease = &(*readLeases[i]);
                }
            } else {
                leased = acquireWrite(*slot.versions, targetMem, a.resourceName);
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
        auto leased = acquireWrite(*slot.versions, targetMem, a.resourceName);
        writeLeases[i].emplace(std::move(*leased));
        execArg.writeLease = &(*writeLeases[i]);
        pendingWrites.push_back({.versions = a.versions, .slotIndex = a.slotIndex, .reduceOp = ReduceOp::None});
    }

    void executeOp(CompiledOp& op) {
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
            if (op.args[i].desc.access == AccessMode::Read) prepareReadArg(op, i, targetMem);
        }
        for (size_t i = 0; i < nArgs; ++i) {
            if (op.args[i].desc.access != AccessMode::Read) prepareWriteArg(op, i, targetMem);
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

        auto completion = op.executor->execute(op.impl, op.info.path, op.info.part, opMeta, execArgs);

        for (size_t i = 0; i < nArgs; ++i) {
            if (!execArgs[i].outMeta || outMetas[i] == initialMetas[i]) continue;
            const auto& a = op.args[i];
            if (a.table)
                a.table->setFieldMeta(a.tableField, a.resourcePart, outMetas[i]);
            else if (a.buffer && !a.isUniform)
                a.buffer->setMeta(a.resourcePart, outMetas[i]);
        }

        for (auto& rl : readLeases) {
            if (rl && completion.status() == Transfer::Completion::Status::Pending) rl->releaseAfter(completion);
            rl.reset();
        }
        for (auto& rl : allReadLeases) {
            if (completion.status() == Transfer::Completion::Status::Pending) rl.releaseAfter(completion);
        }
        allReadLeases.clear();
        for (auto& rl : edgeReadLeases) {
            if (completion.status() == Transfer::Completion::Status::Pending) rl.releaseAfter(completion);
        }
        edgeReadLeases.clear();

        for (const auto& merge : pendingMerges) {
            auto& slot = slots[op.args[merge.argIndex].slotIndex];
            auto prevLease = waitReadSnap(*slot.versions, merge.prevSnap, targetMem);
            auto mergeDone =
                op.executor->reduceBuffer(merge.op, prevLease, *writeLeases[merge.argIndex], merge.dataBytes);
            if (mergeDone.status() == Transfer::Completion::Status::Pending) {
                prevLease.releaseAfter(mergeDone);
                completion = mergeDone;
            }
        }

        for (const auto& ew : pendingEdgeWrites) {
            auto& eSlot = slots[ew.edgeSlot];
            eSlot.current = eSlot.versions->publish(std::move(edgeWriteLeases[ew.leaseIndex]), completion);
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
            if (outSlot.markSynced && outSlot.ownerObject) outSlot.markSynced(outSlot.ownerObject);
            writeLeases[i].reset();
        }
    }

    bool placementChanged() const noexcept {
        if (explicitPlacement || !isRuntimeAlive()) return false;
        const size_t pSize = runtime->placement_.size();
        if (pSize == 0) return false;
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
            slot.initial.reset();
            slot.current.reset();
            slot.activeReduce = ReduceOp::None;
        }

        const bool measureOps = runtime->detailedTimings();
        if (measureOps) opTimings.assign(ops.size(), 0.0);
        const auto stepStart = std::chrono::steady_clock::now();

        for (size_t i = 0; i < ops.size(); ++i) {
            auto& op = ops[i];
            if (op.info.every > 1 && (stepCount % op.info.every != 0)) continue;
            if (measureOps) {
                op.executor->wait();
                const auto t0 = std::chrono::steady_clock::now();
                executeOp(op);
                op.executor->wait();
                const auto t1 = std::chrono::steady_clock::now();
                opTimings[i] = std::chrono::duration<double, std::micro>(t1 - t0).count();
            } else {
                executeOp(op);
            }
        }

        for (auto* ex : touchedExecutors) {
            ex->wait();
            ex->serve();
        }
        for (auto& pub : publications) pub.publication->publish();
        const auto stepEnd = std::chrono::steady_clock::now();
        const double stepUs = std::chrono::duration<double, std::micro>(stepEnd - stepStart).count();
        ++stepCount;
        const uint64_t nextStep = stepCount;
        const uint64_t pid = programId;
        auto partRows = collectPartRows(compiledParts());
        std::span<const double> timingsSpan =
            measureOps ? std::span<const double>(opTimings) : std::span<const double>{};

        if (pid != 0) runtime->recordStepMetrics(pid, nextStep, stepUs, timingsSpan, std::move(partRows));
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
        nextOps.push_back({compiled.name(), int64_t(op.id), op.path, int64_t(op.part), op.deviceId, op.backend,
                           op.variant, op.inPlaceEligible});
    std::vector<EdgeRow> nextEdges;
    for (const auto& e : compiled.edges())
        nextEdges.push_back({compiled.name(), e.fromOp == UINT32_MAX ? int64_t{-1} : int64_t(e.fromOp), int64_t(e.toOp),
                             e.resourceName, int64_t(e.part), int64_t(e.bytes), e.crossDomain});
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

bool Runtime::hasDomain(Transfer::DomainId id) const noexcept {
    return std::ranges::any_of(devices_,
                               [&](const DeviceEntry& d) { return d.executor->memory().provider().domain() == id; });
}

std::vector<std::string> Runtime::deviceIds() const {
    std::vector<std::string> ids;
    ids.reserve(devices_.size());
    for (const auto& d : devices_) ids.push_back(d.id);
    return ids;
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
    for (auto& d : devices_) d.executor->serve();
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
                                std::span<const double> opTimingsUs, std::vector<size_t> partRows) {
    const auto it = programs_.find(programId);
    if (it == programs_.end()) return;
    it->second.stepCount = stepCount;
    it->second.lastStepUs = stepUs;
    it->second.hz = stepUs > 0.0 ? (1e6 / stepUs) : 0.0;
    if (!opTimingsUs.empty()) it->second.opTimingsUs.assign(opTimingsUs.begin(), opTimingsUs.end());
    it->second.partRows = std::move(partRows);
}

void Runtime::unregisterProgram(uint64_t programId) {
    if (programs_.erase(programId) > 0) syncPlanTables();
}

void Runtime::syncPlanTables() {
    std::vector<OpRow> nextOps;
    std::vector<EdgeRow> nextEdges;
    for (const auto& [_, prog] : programs_) {
        for (const auto& op : prog.ops)
            nextOps.push_back({prog.name, int64_t(op.id), op.path, int64_t(op.part), op.deviceId, op.backend,
                               op.variant, op.inPlaceEligible});
        for (const auto& e : prog.edges)
            nextEdges.push_back({prog.name, e.fromOp == UINT32_MAX ? int64_t{-1} : int64_t(e.fromOp), int64_t(e.toOp),
                                 e.resourceName, int64_t(e.part), int64_t(e.bytes), e.crossDomain});
    }
    planTables_.updateAll(std::move(nextOps), std::move(nextEdges));
}

void Runtime::rebuildState(Compiled::State& state) {
    const std::vector<PlacementRule> emptyRules;
    const std::vector<PlacementRule>& placementRules = !state.explicitPlacement ? placement_.rules() : emptyRules;
    const uint64_t placementStamp = placement_.stamp();
    const bool usePlacement = !state.explicitPlacement && !placementRules.empty();

    size_t parts = 1;
    std::vector<size_t> partRows;
    {
        if (devices_.empty()) throw Error("compile('{}'): Runtime has no registered devices", state.name);

        state.close();
        state.publications.clear();
        state.slots.clear();
        state.ops.clear();
        state.opInfos.clear();
        state.edges.clear();
        state.stageSupport.clear();
        state.touchedExecutors.clear();

        std::vector<FlatLeaf> leaves;
        flattenFunction({}, state.sourceFn, 1, leaves, state.resources, state.publications);
        if (leaves.empty()) throw Error("compile('{}'): function has no executable ops", state.name);

        state.hostExecutor = &hostExecutor();
        const std::string hostDevId = hostDeviceId();

        // Автоматическая ребалансировка строк таблиц с `PartitionPolicy::Rebalance` под активные части
        // `PlacementTable`.
        if (usePlacement) {
            std::vector<std::string> stageNames;
            for (const auto& leaf : leaves)
                if (std::ranges::find(stageNames, leaf.fn->name) == stageNames.end())
                    stageNames.push_back(leaf.fn->name);
            const auto waitAll = [this] {
                for (auto& d : devices_) d.executor->wait();
            };
            const auto serve = [this] { serveAll(); };
            for (const auto& res : state.resources) {
                for (const auto& slot : res.slots) {
                    if (slot.autoRebalance && slot.ownerTable && slot.ownerTable->count() > 1)
                        rebalanceTable(*slot.ownerTable, placementRules, stageNames, state.name, *state.hostExecutor,
                                       waitAll, serve);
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

        std::map<SlotKey, size_t> slotIndexMap;
        const auto ensureSlot = [&](const SlotKey& key, std::string slotName, Transfer::Versions* versions,
                                    Data::Table* table, Data::Buffer* buffer, bool isUniform,
                                    void (*syncHost)(void*, BackendExecutorAPI&), void (*markSynced)(void*),
                                    void* ownerObject) -> size_t {
            if (const auto it = slotIndexMap.find(key); it != slotIndexMap.end()) return it->second;
            const size_t idx = state.slots.size();
            state.slots.push_back({.key = key,
                                   .name = std::move(slotName),
                                   .versions = versions,
                                   .table = table,
                                   .buffer = buffer,
                                   .isUniform = isUniform,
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

        const auto& opts = state.opts;
        std::set<std::string> seenStages;
        for (const auto& leaf : leaves) {
            const auto candidates = implementationsFor(*leaf.fn);
            if (candidates.empty())
                throw Error("compile('{}'): function '{}' has no implementations", state.name, leaf.path);

            if (seenStages.insert(leaf.fn->name).second) {
                StageDeviceSupport support{.name = leaf.fn->name};
                for (const auto& dev : devices_) {
                    const bool ok = std::ranges::any_of(
                        candidates, [&](const ImplEntry& impl) { return matchImplForDevice(impl, *dev.executor); });
                    if (ok) support.devices.push_back(dev.id);
                }
                state.stageSupport.push_back(std::move(support));
            }

            std::set<std::pair<uint64_t, std::string_view>> leafAllReads;
            std::set<std::pair<uint64_t, std::string_view>> leafWrites;

            for (size_t part = 0; part < parts; ++part) {
                std::string devId;
                if (usePlacement) {
                    devId = isPartEmpty(part)
                                ? hostDevId
                                : resolvePlacement(placementRules, leaf.fn->name, part, hostDevId, state.name);
                } else {
                    devId = lookupOption(opts.deviceByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part,
                                         opts.defaultDevice);
                }
                const std::string variant =
                    lookupOption(opts.variantByOp, leaf.path, leaf.fn->name, leaf.fn->opKey, part, opts.defaultVariant);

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
                           .part = part,
                           .every = leaf.every};
                op.impl = *chosenImpl;
                op.executor = chosenDev->executor.get();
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
                            const size_t idx = ensureSlot({resolved.resourceId, arg.typeKey, size_t(edgeId)},
                                                          resolved.resourceName, srcSlot->versions[edgeId], nullptr,
                                                          nullptr, false, nullptr, nullptr, nullptr);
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
                        resolved.allSlotIndices.reserve(totalParts);
                        resolved.allVersions.reserve(totalParts);
                        for (size_t p = 0; p < totalParts; ++p) {
                            Transfer::Versions* ver = resolved.table ? &resolved.table->field(resolved.tableField, p)
                                                                     : &resolved.buffer->part(p);
                            const size_t idx = ensureSlot({resolved.resourceId, arg.typeKey, p}, resolved.resourceName,
                                                          ver, resolved.table, resolved.buffer, resolved.isUniform,
                                                          resolved.syncHost, resolved.markSynced, resolved.userObj);
                            resolved.allSlotIndices.push_back(idx);
                            resolved.allVersions.push_back(ver);
                        }
                        resolved.slotIndex = resolved.allSlotIndices.front();
                        leafAllReads.emplace(resolved.resourceId, arg.typeKey);
                    } else {
                        resolved.slotIndex =
                            ensureSlot({resolved.resourceId, arg.typeKey, resolved.resourcePart}, resolved.resourceName,
                                       resolved.versions, resolved.table, resolved.buffer, resolved.isUniform,
                                       resolved.syncHost, resolved.markSynced, resolved.userObj);
                        if (arg.access != AccessMode::Read) {
                            if (!opWriteSlots.insert(resolved.slotIndex).second)
                                throw Error("compile('{}'): op '{}' writes resource '{}' more than once", state.name,
                                            leaf.path, resolved.resourceName);
                            leafWrites.emplace(resolved.resourceId, arg.typeKey);
                        }
                    }
                    op.args.push_back(std::move(resolved));
                }
                state.opInfos.push_back(op.info);
                state.ops.push_back(std::move(op));
            }

            for (const auto& key : leafAllReads) {
                if (leafWrites.contains(key))
                    throw Error("compile('{}'): leaf '{}' cannot both read All<T> and write T on the same resource",
                                state.name, leaf.path);
            }
        }

        for (const auto& op : state.ops)
            for (const auto& a : op.args)
                if (a.desc.scope == Scope::Initial) state.slots[a.slotIndex].needsInitial = true;

        std::vector<std::optional<uint32_t>> lastWriter(state.slots.size());
        std::vector<bool> alwaysWritten(state.slots.size(), false);
        std::vector<ReduceOp> lastReduce(state.slots.size(), ReduceOp::None);
        for (uint32_t opIdx = 0; opIdx < state.ops.size(); ++opIdx) {
            auto& op = state.ops[opIdx];
            for (auto& a : op.args) {
                const size_t s = a.slotIndex;
                const uint64_t bytes = argBytes(a);
                if (a.desc.scope == Scope::Outgoing && a.desc.access == AccessMode::Write) {
                    for (size_t es : a.edgeSlotIndices) {
                        lastWriter[es] = opIdx;
                        if (op.info.every == 1) alwaysWritten[es] = true;
                    }
                } else if (a.desc.scope == Scope::Incoming && a.desc.access == AccessMode::Read) {
                    for (size_t es : a.edgeSlotIndices) {
                        const uint32_t from = lastWriter[es] ? *lastWriter[es] : UINT32_MAX;
                        const bool cross = from != UINT32_MAX && state.ops[from].info.deviceId != op.info.deviceId;
                        state.edges.push_back({.fromOp = from,
                                               .toOp = opIdx,
                                               .resourceName = a.resourceName,
                                               .part = op.info.part,
                                               .bytes = bytes,
                                               .crossDomain = cross});
                    }
                } else if (a.desc.scope == Scope::All && a.desc.access == AccessMode::Read) {
                    for (size_t p = 0; p < a.allSlotIndices.size(); ++p) {
                        const size_t ps = a.allSlotIndices[p];
                        if (!alwaysWritten[ps]) state.slots[ps].readBeforeWrite = true;
                        const uint32_t from = lastWriter[ps] ? *lastWriter[ps] : UINT32_MAX;
                        const bool cross = from != UINT32_MAX && state.ops[from].info.deviceId != op.info.deviceId;
                        state.edges.push_back({.fromOp = from,
                                               .toOp = opIdx,
                                               .resourceName = a.resourceName,
                                               .part = p,
                                               .bytes = bytes,
                                               .crossDomain = cross});
                    }
                } else if (a.desc.access == AccessMode::Read) {
                    if (a.desc.scope == Scope::Initial || !alwaysWritten[s]) state.slots[s].readBeforeWrite = true;
                    const uint32_t from =
                        (a.desc.scope == Scope::Initial || !lastWriter[s]) ? UINT32_MAX : *lastWriter[s];
                    const bool cross = from != UINT32_MAX && state.ops[from].info.deviceId != op.info.deviceId;
                    state.edges.push_back({.fromOp = from,
                                           .toOp = opIdx,
                                           .resourceName = a.resourceName,
                                           .part = op.info.part,
                                           .bytes = bytes,
                                           .crossDomain = cross});
                } else if (a.desc.access == AccessMode::ReadWrite) {
                    if (!alwaysWritten[s]) state.slots[s].readBeforeWrite = true;
                    const uint32_t from = lastWriter[s] ? *lastWriter[s] : UINT32_MAX;
                    const bool cross = from != UINT32_MAX && state.ops[from].info.deviceId != op.info.deviceId;
                    state.edges.push_back({.fromOp = from,
                                           .toOp = opIdx,
                                           .resourceName = a.resourceName,
                                           .part = op.info.part,
                                           .bytes = bytes,
                                           .crossDomain = cross});
                    a.inPlaceEligible = opts.allowInPlace && !state.slots[s].needsInitial;
                    if (a.inPlaceEligible) op.info.inPlaceEligible = state.opInfos[opIdx].inPlaceEligible = true;
                    lastWriter[s] = opIdx;
                    lastReduce[s] = ReduceOp::None;
                    if (op.info.every == 1) alwaysWritten[s] = true;
                } else if (a.desc.access == AccessMode::Reduce) {
                    if (lastReduce[s] != ReduceOp::None && lastReduce[s] != a.desc.reduce)
                        throw Error("compile('{}'): op '{}' mixes incompatible ReduceOps on '{}'", state.name,
                                    op.info.path, a.resourceName);
                    if (lastWriter[s]) {
                        const uint32_t from = *lastWriter[s];
                        const bool cross = state.ops[from].info.deviceId != op.info.deviceId;
                        state.edges.push_back({.fromOp = from,
                                               .toOp = opIdx,
                                               .resourceName = a.resourceName,
                                               .part = op.info.part,
                                               .bytes = bytes,
                                               .crossDomain = cross});
                    }
                    lastWriter[s] = opIdx;
                    lastReduce[s] = a.desc.reduce;
                    if (op.info.every == 1) alwaysWritten[s] = true;
                } else {
                    lastWriter[s] = opIdx;
                    lastReduce[s] = ReduceOp::None;
                    if (op.info.every == 1) alwaysWritten[s] = true;
                }
            }
        }

        state.usedRuntimePlacement = usePlacement;
        state.placementStamp = placementStamp;
        state.compiledRevision = topologyRevision_;
        partRows = state.collectPartRows(parts);
    }

    if (state.programId != 0) {
        publishProgramSnapshot({.id = state.programId,
                                .name = state.name,
                                .parts = parts,
                                .explicitPlacement = state.explicitPlacement,
                                .stepCount = state.stepCount,
                                .stages = state.stageSupport,
                                .ops = state.opInfos,
                                .edges = state.edges,
                                .partRows = std::move(partRows)});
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
