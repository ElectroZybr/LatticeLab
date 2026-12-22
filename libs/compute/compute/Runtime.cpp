#include "Runtime.hpp"

#include <algorithm>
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
    std::string_view resourceName;
    Transfer::Versions* versions = nullptr;
    Data::Table* table = nullptr;
    Data::Buffer* buffer = nullptr;
    bool isUniform = false;
    uint64_t uniformBytes = 0;
    void (*syncUniform)(void*, BackendExecutorAPI&) = nullptr;
    void* uniformObject = nullptr;
    void* userObj = nullptr;
    size_t slotIndex = 0; // индекс в state->slots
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
    std::string_view name;
    Transfer::Versions* versions = nullptr;
    Data::Table* table = nullptr;
    Data::Buffer* buffer = nullptr;
    bool isUniform = false;
    bool needsInitial = false;
    void (*syncUniform)(void*, BackendExecutorAPI&) = nullptr;
    void* uniformObject = nullptr;
    std::optional<Transfer::Snapshot> initial;
    std::optional<Transfer::Snapshot> current;
};

struct FlatLeaf {
    std::string path;
    std::shared_ptr<Function> fn;
};

void flattenFunction(const std::string& prefix, const Function& fn, std::vector<FlatLeaf>& out) {
    if (!fn.steps.empty()) {
        for (const auto& step : fn.steps) {
            for (uint32_t r = 0; r < step.repeat; ++r) {
                std::string childPath = prefix.empty() ? step.fn->name : (prefix + "/" + step.fn->name);
                if (step.repeat > 1) childPath += "[" + std::to_string(r) + "]";
                flattenFunction(childPath, *step.fn, out);
            }
        }
        return;
    }
    if (!fn.signature.empty() || !fn.impls.empty()) {
        out.push_back({prefix.empty() ? fn.name : prefix, std::make_shared<Function>(fn)});
    }
}

void mergeResources(std::vector<BoundResource>& all, const std::vector<BoundResource>& incoming) {
    for (const auto& res : incoming) {
        const auto it = std::ranges::find_if(all, [&](const BoundResource& existing) { return existing.id == res.id; });
        if (it == all.end()) all.push_back(res);
    }
}

bool matchImplForDevice(const ImplEntry& impl, const BackendExecutorAPI& exec) {
    return impl.backend == exec.backend() && (exec.capsMask() & impl.requiredCaps) == impl.requiredCaps;
}

} // namespace

struct Compiled::State {
    std::string name;
    Runtime* runtime = nullptr;
    BackendExecutorAPI* hostExecutor = nullptr;
    std::vector<BoundResource> resources;
    std::vector<SlotState> slots;
    std::vector<CompiledOp> ops;
    std::vector<OpInfo> opInfos;
    std::vector<EdgeInfo> edges;
    std::set<BackendExecutorAPI*> touchedExecutors;

    // Статистика исполнения
    uint64_t inPlaceReuses = 0;
    uint64_t cowFallbacks = 0;
    uint64_t crossDomainCopies = 0;

    // Многоразовые буферы на горячем пути
    std::vector<std::optional<Transfer::ReadLease>> readLeases;
    std::vector<std::optional<Transfer::WriteLease>> writeLeases;
    std::vector<ExecArg> execArgs;
    std::vector<Transfer::Versions*> writeVersions;
    std::vector<size_t> writeSlots;

    void checkAlive() const {
        for (const auto& res : resources) {
            if (!res.isAlive())
                throw Error("compiled '{}': bound resource {} was destroyed before execution", name, res.id);
        }
    }

    void close() {
        readLeases.clear();
        writeLeases.clear();
        for (auto& slot : slots) {
            slot.initial.reset();
            slot.current.reset();
        }
        ops.clear();
        touchedExecutors.clear();
    }

    void stepOnce() {
        checkAlive();

        // 1. Ленивая синхронизация Uniform-ресурсов (0 копий, если не менялись)
        for (auto& slot : slots) {
            if (slot.isUniform && slot.syncUniform && slot.uniformObject)
                slot.syncUniform(slot.uniformObject, *hostExecutor);
            slot.initial.reset();
            slot.current.reset();
        }

        // 2. Исполнение операций в топологическом порядке
        for (auto& op : ops) {
            const size_t nArgs = op.args.size();
            readLeases.clear();
            readLeases.resize(nArgs);
            writeLeases.clear();
            writeLeases.resize(nArgs);
            execArgs.clear();
            execArgs.resize(nArgs);
            writeVersions.clear();
            writeSlots.clear();

            Data::PartMeta opMeta{};
            for (const auto& a : op.args) {
                if (a.table) {
                    opMeta = a.table->meta(op.info.part);
                    break;
                }
                if (a.buffer && !a.isUniform) {
                    opMeta = a.buffer->meta(op.info.part);
                    break;
                }
            }

            // 2a. Подготовка входов и выходов
            for (size_t i = 0; i < nArgs; ++i) {
                const auto& a = op.args[i];
                auto& slot = slots[a.slotIndex];
                auto& execArg = execArgs[i];
                execArg.desc = a.desc;
                execArg.versions = a.versions;
                execArg.meta = a.table ? a.table->meta(op.info.part)
                                       : (a.buffer ? a.buffer->meta(a.isUniform ? 0 : op.info.part) : opMeta);
                execArg.uniformBytes = a.uniformBytes;
                execArg.userObj = a.userObj;

                auto& targetMem = op.executor->memory();

                if (a.desc.access == AccessMode::Read) {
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
                        throw Error("compiled '{}': op '{}' reads uninitialized resource '{}'", name, op.info.path,
                                    a.resourceName);
                    if (snap->domain() != targetMem.provider().domain()) ++crossDomainCopies;
                    auto delivery = slot.versions->read(*snap, targetMem);
                    while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
                        runtime->serveAll();
                        targetMem.serve();
                    }
                    delivery.completion().requireReady();
                    readLeases[i].emplace(delivery.read());
                    execArg.readLease = &(*readLeases[i]);
                } else if (a.desc.access == AccessMode::ReadWrite) {
                    if (!slot.current) {
                        if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
                        slot.current = slot.needsInitial ? slot.initial : slot.versions->source().latest();
                    }
                    if (!slot.current)
                        throw Error("compiled '{}': op '{}' read-writes uninitialized resource '{}'", name,
                                    op.info.path, a.resourceName);

                    std::optional<Transfer::WriteLease> leased;
                    if (a.inPlaceEligible && slot.current->domain() == targetMem.provider().domain()) {
                        // Не пытаемся переиспользовать in-place, если снимок совпадает с `initial` этого шага.
                        const bool heldByInitial = slot.initial && slot.initial->stamp() == slot.current->stamp();
                        if (!heldByInitial) {
                            leased = slot.versions->acquireInPlace(slot.current, targetMem);
                            if (leased) ++inPlaceReuses;
                        }
                    }
                    if (!leased) {
                        ++cowFallbacks;
                        // CoW-откат: копируем текущую версию в новый буфер домена исполнителя
                        if (slot.current->domain() != targetMem.provider().domain()) ++crossDomainCopies;
                        auto delivery = slot.versions->read(*slot.current, targetMem);
                        while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
                            runtime->serveAll();
                            targetMem.serve();
                        }
                        delivery.completion().requireReady();
                        auto srcLease = delivery.read();
                        leased = slot.versions->write(targetMem);
                        if (!leased) {
                            for (auto* ex : touchedExecutors) ex->wait();
                            runtime->serveAll();
                            leased = slot.versions->write(targetMem);
                        }
                        if (!leased)
                            throw Error("compiled '{}': no free buffer for CoW write of '{}'", name, a.resourceName);
                        readLeases[i].emplace(std::move(srcLease));
                        execArg.readLease = &(*readLeases[i]);
                    }
                    writeLeases[i].emplace(std::move(*leased));
                    execArg.writeLease = &(*writeLeases[i]);
                    writeVersions.push_back(a.versions);
                    writeSlots.push_back(a.slotIndex);
                } else {
                    // Write / Reduce
                    if (slot.needsInitial && !slot.initial) slot.initial = slot.versions->source().latest();
                    auto leased = slot.versions->write(targetMem);
                    if (!leased) {
                        for (auto* ex : touchedExecutors) ex->wait();
                        runtime->serveAll();
                        leased = slot.versions->write(targetMem);
                    }
                    if (!leased) throw Error("compiled '{}': no free buffer to write '{}'", name, a.resourceName);
                    writeLeases[i].emplace(std::move(*leased));
                    execArg.writeLease = &(*writeLeases[i]);
                    writeVersions.push_back(a.versions);
                    writeSlots.push_back(a.slotIndex);
                }
            }

            // 2b. Выполнение ядра
            auto completion = op.executor->execute(op.impl, op.info.path, op.info.part, opMeta, execArgs);

            // 2c. Удержание входных буферов до окончания GPU-работы и публикация выходов
            for (auto& rl : readLeases) {
                if (rl && completion.status() == Transfer::Completion::Status::Pending) {
                    rl->releaseAfter(completion);
                }
                rl.reset();
            }
            size_t wi = 0;
            for (size_t i = 0; i < nArgs; ++i) {
                if (!writeLeases[i]) continue;
                auto snap = writeVersions[wi]->publish(std::move(*writeLeases[i]), completion);
                slots[writeSlots[wi]].current = std::move(snap);
                writeLeases[i].reset();
                ++wi;
            }
        }

        // 3. Ожидание завершения всех асинхронных устройств
        for (auto* ex : touchedExecutors) {
            ex->wait();
            ex->serve();
        }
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

void Compiled::close() {
    if (state_) state_->close();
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

Runtime::~Runtime() { devices_.clear(); }

void Runtime::addDevice(std::string id, std::unique_ptr<BackendExecutorAPI> executor) {
    if (id.empty() || !executor) throw Error("addDevice requires non-empty id and executor");
    if (hasDevice(id)) throw Error("device '{}' already registered", id);
    devices_.push_back({std::move(id), std::move(executor)});
}

void Runtime::removeDevice(std::string_view id) {
    std::erase_if(devices_, [&](const DeviceEntry& d) { return d.id == id; });
}

bool Runtime::hasDevice(std::string_view id) const noexcept {
    return std::ranges::any_of(devices_, [&](const DeviceEntry& d) { return d.id == id; });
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
    if (!devices_.empty()) return *devices_.front().executor;
    throw Error("Runtime has no registered devices");
}

Transfer::DomainAPI& Runtime::hostDomain() { return hostExecutor().memory(); }

void Runtime::serveAll() {
    for (auto& d : devices_) d.executor->serve();
}

void Runtime::registerImpl(std::string opKey, ImplEntry entry) {
    if (opKey.empty()) throw Error("registerImpl requires non-empty opKey");
    catalog_[std::move(opKey)].push_back(std::move(entry));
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

Compiled Runtime::compileImpl(std::string name, const Function& fn, const CompileOptions& opts,
                              std::vector<BoundResource> resources) {
    if (devices_.empty()) throw Error("compile('{}'): Runtime has no registered devices", name);

    std::vector<FlatLeaf> leaves;
    flattenFunction({}, fn, leaves);
    if (leaves.empty()) throw Error("compile('{}'): function has no executable ops", name);

    auto state = std::make_unique<Compiled::State>();
    state->name = std::move(name);
    state->runtime = this;
    state->hostExecutor = &hostExecutor();
    state->resources = std::move(resources);
    for (const auto& leaf : leaves) mergeResources(state->resources, leaf.fn->bound);

    // Определение числа частей из первого многочастного ресурса
    size_t parts = 1;
    for (const auto& res : state->resources) {
        for (const auto& slot : res.slots) {
            if (slot.parts > 1) {
                parts = slot.parts;
                break;
            }
        }
        if (parts > 1) break;
    }

    std::map<SlotKey, size_t> slotIndexMap;
    const auto ensureSlot = [&](const SlotKey& key, std::string_view slotName, Transfer::Versions* versions,
                                Data::Table* table, Data::Buffer* buffer, bool isUniform,
                                void (*syncUniform)(void*, BackendExecutorAPI&), void* uniformObj) -> size_t {
        if (const auto it = slotIndexMap.find(key); it != slotIndexMap.end()) return it->second;
        const size_t idx = state->slots.size();
        state->slots.push_back({.key = key,
                                .name = slotName,
                                .versions = versions,
                                .table = table,
                                .buffer = buffer,
                                .isUniform = isUniform,
                                .syncUniform = syncUniform,
                                .uniformObject = uniformObj});
        slotIndexMap.emplace(key, idx);
        return idx;
    };

    const auto findResourceForArg = [&](const ArgDesc& arg, size_t part) -> ResolvedArg {
        std::vector<ResolvedArg> matches;
        for (size_t ri = 0; ri < state->resources.size(); ++ri) {
            const auto& res = state->resources[ri];
            for (const auto& slot : res.slots) {
                if (slot.ownerTable) {
                    if (const auto fid = slot.ownerTable->findByTypeKey(arg.typeKey)) {
                        const size_t p = slot.ownerTable->count() == 1 ? 0 : part;
                        matches.push_back({.desc = arg,
                                           .resourceIndex = ri,
                                           .resourceId = res.id,
                                           .resourceName = slot.ownerTable->name(*fid),
                                           .versions = &slot.ownerTable->field(*fid, p),
                                           .table = slot.ownerTable});
                    }
                } else if (slot.typeKey == arg.typeKey) {
                    const size_t p = slot.parts == 1 ? 0 : part;
                    matches.push_back({.desc = arg,
                                       .resourceIndex = ri,
                                       .resourceId = res.id,
                                       .resourceName = slot.name,
                                       .versions = slot.versions.at(p),
                                       .buffer = slot.ownerBuffer,
                                       .isUniform = slot.isUniform,
                                       .uniformBytes = slot.uniformBytes,
                                       .syncUniform = slot.syncUniform,
                                       .uniformObject = slot.uniformObject,
                                       .userObj = slot.ownerBuffer});
                }
            }
        }
        if (matches.empty())
            throw Error("compile('{}'): no bound resource matches arg '{}' ({})", state->name, arg.typeName,
                        arg.typeKey);
        if (matches.size() > 1)
            throw Error("compile('{}'): ambiguous resource for arg '{}' ({} candidates)", state->name, arg.typeName,
                        matches.size());
        return matches.front();
    };

    // Разворачиваем листья × части и выбираем устройство + реализацию
    for (const auto& leaf : leaves) {
        const auto candidates = implementationsFor(*leaf.fn);
        if (candidates.empty())
            throw Error("compile('{}'): function '{}' has no implementations", state->name, leaf.path);

        // Выбор устройства
        std::string devId = opts.defaultDevice;
        if (const auto it = opts.deviceByOp.find(leaf.path); it != opts.deviceByOp.end())
            devId = it->second;
        else if (const auto it2 = opts.deviceByOp.find(leaf.fn->name); it2 != opts.deviceByOp.end())
            devId = it2->second;
        else if (const auto it3 = opts.deviceByOp.find(leaf.fn->opKey); it3 != opts.deviceByOp.end())
            devId = it3->second;

        std::string variant = opts.defaultVariant;
        if (const auto it = opts.variantByOp.find(leaf.path); it != opts.variantByOp.end())
            variant = it->second;
        else if (const auto it2 = opts.variantByOp.find(leaf.fn->name); it2 != opts.variantByOp.end())
            variant = it2->second;
        else if (const auto it3 = opts.variantByOp.find(leaf.fn->opKey); it3 != opts.variantByOp.end())
            variant = it3->second;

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
            throw Error("compile('{}'): no compatible implementation for '{}' (device='{}', variant='{}')", state->name,
                        leaf.path, devId, variant);

        // Прогрев шейдеров и проверка констант при compile(...)
        chosenDev->executor->warmup(*chosenImpl, leaf.path);
        state->touchedExecutors.insert(chosenDev->executor.get());

        for (size_t part = 0; part < parts; ++part) {
            CompiledOp op;
            op.info = {.id = uint32_t(state->ops.size()),
                       .path = leaf.path,
                       .opKey = leaf.fn->opKey,
                       .deviceId = chosenDev->id,
                       .backend = std::string(chosenDev->executor->backend()),
                       .variant = chosenImpl->variant,
                       .part = part};
            op.impl = *chosenImpl;
            op.executor = chosenDev->executor.get();
            op.args.reserve(leaf.fn->signature.size());

            for (const auto& arg : leaf.fn->signature) {
                auto resolved = findResourceForArg(arg, part);
                const size_t keyPart = resolved.isUniform ? 0 : part;
                resolved.slotIndex = ensureSlot({resolved.resourceId, arg.typeKey, keyPart}, resolved.resourceName,
                                                resolved.versions, resolved.table, resolved.buffer, resolved.isUniform,
                                                resolved.syncUniform, resolved.uniformObject);
                op.args.push_back(std::move(resolved));
            }
            state->opInfos.push_back(op.info);
            state->ops.push_back(std::move(op));
        }
    }

    // Сначала отмечаем слоты, которым требуется снимок `Initial` (например, `PrevForce`).
    for (const auto& op : state->ops)
        for (const auto& a : op.args)
            if (a.desc.scope == Scope::Initial) state->slots[a.slotIndex].needsInitial = true;

    // Построение рёбер зависимостей и статический допуск к `inPlace`
    std::vector<std::optional<uint32_t>> lastWriter(state->slots.size());
    for (uint32_t opIdx = 0; opIdx < state->ops.size(); ++opIdx) {
        auto& op = state->ops[opIdx];
        for (size_t ai = 0; ai < op.args.size(); ++ai) {
            auto& a = op.args[ai];
            const size_t s = a.slotIndex;
            if (a.desc.access == AccessMode::Read) {
                const uint32_t from = (a.desc.scope == Scope::Initial || !lastWriter[s]) ? UINT32_MAX : *lastWriter[s];
                const bool cross = from != UINT32_MAX && state->ops[from].info.deviceId != op.info.deviceId;
                state->edges.push_back({.fromOp = from,
                                        .toOp = opIdx,
                                        .resourceName = a.resourceName,
                                        .part = op.info.part,
                                        .crossDomain = cross});
            } else if (a.desc.access == AccessMode::ReadWrite) {
                const uint32_t from = lastWriter[s] ? *lastWriter[s] : UINT32_MAX;
                const bool cross = from != UINT32_MAX && state->ops[from].info.deviceId != op.info.deviceId;
                state->edges.push_back({.fromOp = from,
                                        .toOp = opIdx,
                                        .resourceName = a.resourceName,
                                        .part = op.info.part,
                                        .crossDomain = cross});
                a.inPlaceEligible = opts.allowInPlace && !state->slots[s].needsInitial;
                if (a.inPlaceEligible) op.info.inPlaceEligible = state->opInfos[opIdx].inPlaceEligible = true;
                lastWriter[s] = opIdx;
            } else {
                lastWriter[s] = opIdx;
            }
        }
    }

    return Compiled{std::move(state)};
}

} // namespace Compute
