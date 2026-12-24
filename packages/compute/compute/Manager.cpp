#include "Manager.hpp"

#include <algorithm>
#include <chrono>

#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <lattice-tools/Exception.hpp>

namespace Compute {
namespace {

using Error = Lattice::Exception<Manager>;

struct LinkSample {
    double latencyUs = 0.0;
    double invBwUsPerByte = 0.0;
};

TransferCostFn buildTopologyTransferFn(const Topology::TopologyAPI* topology, std::span<const std::string> devices) {
    if (!topology || devices.size() < 2) return {};
    constexpr uint64_t kSmallBytes = 4096;
    constexpr uint64_t kLargeBytes = 1048576;
    auto samples = std::make_shared<std::map<std::pair<std::string, std::string>, LinkSample>>();

    for (const auto& from : devices) {
        for (const auto& to : devices) {
            if (from == to) continue;
            const auto tSmall = topology->transferUs(from, to, kSmallBytes);
            const auto tLarge = topology->transferUs(from, to, kLargeBytes);
            if (!tSmall || !tLarge) continue;
            const double invBw = std::max(0.0, (*tLarge - *tSmall) / static_cast<double>(kLargeBytes - kSmallBytes));
            const double lat = std::max(0.0, *tSmall - static_cast<double>(kSmallBytes) * invBw);
            samples->emplace(std::pair{from, to}, LinkSample{.latencyUs = lat, .invBwUsPerByte = invBw});
        }
    }
    if (samples->empty()) return {};

    return [samples = std::move(samples)](std::string_view fromDev, std::string_view toDev, uint64_t bytes) -> double {
        if (fromDev == toDev || bytes == 0) return 0.0;
        if (const auto it = samples->find({std::string(fromDev), std::string(toDev)}); it != samples->end())
            return it->second.latencyUs + static_cast<double>(bytes) * it->second.invBwUsPerByte;
        return CostModel::DefaultCopyLatencyUs + static_cast<double>(bytes) / CostModel::DefaultCopyBytesPerUs;
    };
}

} // namespace

class Manager::ProgramControl final : public ProgramHandle::Control {
public:
    ProgramControl(Manager& manager, std::weak_ptr<int> alive, uint64_t id) noexcept
        : manager_(manager), alive_(std::move(alive)), id_(id) {}
    void update(Function fn) override {
        if (!alive_.expired()) manager_.updateProgram(id_, std::move(fn));
    }
    void step() override {
        if (!alive_.expired()) manager_.stepProgram(id_);
    }
    void close() override {
        if (const uint64_t prev = id_.exchange(0, std::memory_order_acq_rel); prev != 0 && !alive_.expired())
            manager_.removeProgram(prev);
    }

private:
    Manager& manager_;
    std::weak_ptr<int> alive_;
    std::atomic<uint64_t> id_;
};

void Manager::registerImpl(std::string opKey, ImplEntry entry) {
    commands_.call([this, key = std::move(opKey), entry = std::move(entry)]() mutable {
        runtime_.registerImpl(std::move(key), std::move(entry));
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
}

ProgramHandle Manager::createProgram(std::string name, Function fn) {
    const uint64_t id = nextProgramId_.fetch_add(1, std::memory_order_relaxed);
    commands_.call([this, id, name = std::move(name), fn = std::move(fn)]() mutable {
        slots_.emplace(id, ProgramSlot{.name = std::move(name), .fn = std::move(fn), .dirtyFn = true});
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
    return ProgramHandle{std::make_unique<ProgramControl>(*this, alive_, id)};
}

void Manager::updateProgram(uint64_t id, Function fn) {
    commands_.call([this, id, fn = std::move(fn)]() mutable {
        auto it = slots_.find(id);
        if (it == slots_.end()) return;
        it->second.compiled.close();
        it->second.fn = std::move(fn);
        it->second.dirtyFn = true;
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
}

void Manager::stepProgram(uint64_t id) {
    commands_.call([this, id] {
        auto it = slots_.find(id);
        if (it == slots_.end()) throw Error("unknown compute program {}", id);
        auto& slot = it->second;
        if (!slot.fn.hasExecutableOps()) throw Error("program '{}' has no executable ops", slot.name);
        if (slot.dirtyFn) {
            slot.compiled.close();
            slot.compiled = runtime_.compile(slot.name, slot.fn);
            slot.dirtyFn = false;
        } else if (slot.compiled.stale()) {
            slot.compiled.recompile();
        }
        slot.compiled();
        tickPolicyAndPublish();
    });
}

void Manager::removeProgram(uint64_t id) {
    commands_.call([this, id] {
        auto it = slots_.find(id);
        if (it == slots_.end()) return;
        it->second.compiled.close();
        slots_.erase(it);
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
}

void Manager::run() {
    commands_.beginServing();
    try {
        while (!stop_.load(std::memory_order_acquire)) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
            commands_.runUntil(deadline, [this] { return stop_.load(std::memory_order_acquire); });
        }
    } catch (...) {
        commands_.endServing();
        throw;
    }
    commands_.endServing();
    stop_.store(false, std::memory_order_release);
}

void Manager::requestStop() {
    stop_.store(true, std::memory_order_release);
    commands_.wake();
}

void Manager::syncDevicesOnOwner(const std::vector<CpuDeviceRef>& cpus, const std::vector<GpuDeviceRef>& gpus) {
    std::map<std::string, Machine::CpuDevice*> nextCpus;
    std::map<std::string, Machine::GpuDevice*> nextGpus;
    std::string firstHost;
    for (const auto& ref : cpus) {
        if (!ref.device || ref.name.empty()) continue;
        nextCpus[ref.name] = ref.device;
        if (firstHost.empty() || ref.device->host()) firstHost = ref.name;
    }
    for (const auto& ref : gpus)
        if (ref.device && !ref.name.empty()) nextGpus[ref.name] = ref.device;

    for (const auto& [name, ptr] : syncedCpus_)
        if (auto it = nextCpus.find(name); it == nextCpus.end() || it->second != ptr) runtime_.removeDevice(name);
    for (const auto& [name, ptr] : syncedGpus_)
        if (auto it = nextGpus.find(name); it == nextGpus.end() || it->second != ptr) runtime_.removeDevice(name);
    for (const auto& [name, ptr] : nextCpus)
        if (auto it = syncedCpus_.find(name); it == syncedCpus_.end() || it->second != ptr)
            Cpu::addDevice(runtime_, name, *ptr);
    for (const auto& [name, ptr] : nextGpus)
        if (auto it = syncedGpus_.find(name); it == syncedGpus_.end() || it->second != ptr)
            Wgpu::addDevice(runtime_, name, *ptr);

    syncedCpus_ = std::move(nextCpus);
    syncedGpus_ = std::move(nextGpus);
    if (!firstHost.empty()) runtime_.placement().ensureDefaultDevice(firstHost);
}

void Manager::configure(std::vector<CpuDeviceRef> cpus, std::vector<GpuDeviceRef> gpus, PolicyAPI* policy,
                        const Topology::TopologyAPI* topology) {
    std::vector<std::string> names;
    names.reserve(cpus.size() + gpus.size());
    for (const auto& c : cpus)
        if (c.device && !c.name.empty()) names.push_back(c.name);
    for (const auto& g : gpus)
        if (g.device && !g.name.empty()) names.push_back(g.name);
    std::ranges::sort(names);
    TransferCostFn xfer = buildTopologyTransferFn(topology, names);
    const bool hasTopo = topology != nullptr;

    commands_.call(
        [this, cpus = std::move(cpus), gpus = std::move(gpus), policy, xfer = std::move(xfer), hasTopo]() mutable {
            syncDevicesOnOwner(cpus, gpus);
            policy_ = policy;
            transferCost_ = std::move(xfer);
            hasTopology_ = hasTopo;
            tickPolicyAndPublish();
        });
    snapshots_.pullOnHost();
}

void Manager::detachPolicy(PolicyAPI* policy) {
    commands_.call([this, policy] {
        if (policy_ == policy) policy_ = nullptr;
    });
}

void Manager::setTimings(bool enabled) {
    timings = enabled;
    timings_.store(enabled, std::memory_order_release);
    commands_.call([this] { tickPolicyAndPublish(); });
    if (!commands_.serving()) snapshots_.pullOnHost();
}

std::vector<std::string> Manager::deviceChoices() const {
    const auto& devs = snapshots_.current().devices;
    std::vector<std::string> out;
    out.reserve(devs.size());
    for (const auto& d : devs) out.push_back(d.id);
    return out;
}

Manager::ProgramSlot* Manager::findSlotByNodeName(std::string_view nodeName) {
    for (auto& [_, slot] : slots_)
        if (sanitizeProgramNodeName(slot.name) == nodeName) return &slot;
    return nullptr;
}

void Manager::mutatePlacementOnOwner(const std::function<void()>& mutate, ProgramSlot* onlySlot) {
    const Placement prev = runtime_.placement();
    const auto recompile = [&] {
        if (onlySlot) {
            if (!onlySlot->dirtyFn && onlySlot->compiled.stale()) onlySlot->compiled.recompile();
            return;
        }
        for (auto& [_, slot] : slots_)
            if (!slot.dirtyFn && slot.compiled.stale()) slot.compiled.recompile();
    };
    try {
        mutate();
        recompile();
    } catch (...) {
        runtime_.placement() = prev;
        try {
            recompile();
        } catch (...) {}
        throw;
    }
    tickPolicyAndPublish();
}

void Manager::setDefaultDevice(std::string device) {
    commands_.call([this, dev = std::move(device)]() mutable {
        mutatePlacementOnOwner([&] { runtime_.placement().setDefaultDevice(std::move(dev)); });
    });
    snapshots_.pullOnHost();
}

void Manager::setProgramParts(std::string_view nodeName, int64_t parts) {
    if (parts < 1) throw Error("parts must be >= 1");
    commands_.call([this, key = std::string(nodeName), parts] {
        auto* slot = findSlotByNodeName(key);
        if (!slot) throw Error("unknown compute program '{}'", key);
        if (!slot->dirtyFn) {
            for (const auto& prog : runtime_.programs()) {
                if (prog.name != slot->name) continue;
                if (prog.explicitPlacement) throw Error("program '{}' uses explicit compile options", slot->name);
                if (static_cast<size_t>(parts) > prog.parts)
                    throw Error("parts {} exceeds available slots {} for '{}'", parts, prog.parts, slot->name);
            }
        }
        mutatePlacementOnOwner([&] { runtime_.placement().setProgramParts(slot->name, static_cast<size_t>(parts)); },
                               slot);
    });
    snapshots_.pullOnHost();
}

void Manager::setProgramFunctionDevice(std::string_view nodeName, size_t row, std::string device) {
    commands_.call([this, key = std::string(nodeName), row, dev = std::move(device)]() mutable {
        auto* slot = findSlotByNodeName(key);
        if (!slot) throw Error("unknown compute program '{}'", key);
        if (slot->dirtyFn) throw Error("program '{}' is not compiled yet", slot->name);
        const auto progs = runtime_.programs();
        const auto progIt = std::ranges::find_if(progs, [&](const ProgramSnapshot& p) { return p.name == slot->name; });
        if (progIt == progs.end()) throw Error("program '{}' has no compiled snapshot", slot->name);
        if (progIt->explicitPlacement) throw Error("program '{}' uses explicit compile options", slot->name);
        if (row >= progIt->ops.size()) throw Error("function row {} out of range [0, {})", row, progIt->ops.size());
        const auto& op = progIt->ops[row];
        if (op.kind != OpKind::Run) throw Error("cannot assign device on copy operation '{}'", op.path);
        const std::string trimmed{detail::trim(dev)};
        if (!runtime_.hasDevice(trimmed)) throw Error("unknown device '{}'", trimmed);
        const auto stageIt =
            std::ranges::find_if(progIt->stages, [&](const StageDeviceSupport& s) { return s.name == op.stageName; });
        if (stageIt != progIt->stages.end() && std::ranges::find(stageIt->devices, trimmed) == stageIt->devices.end())
            throw Error("stage '{}' does not support device '{}'", op.stageName, trimmed);

        mutatePlacementOnOwner([&] { runtime_.placement().setOpDevice(slot->name, op.stageName, op.part, trimmed); },
                               slot);
    });
    snapshots_.pullOnHost();
}

void Manager::setProgramTriggerDevice(std::string_view nodeName, size_t row, std::string device) {
    commands_.call([this, key = std::string(nodeName), row, dev = std::move(device)]() mutable {
        auto* slot = findSlotByNodeName(key);
        if (!slot) throw Error("unknown compute program '{}'", key);
        if (slot->dirtyFn) throw Error("program '{}' is not compiled yet", slot->name);
        const auto progs = runtime_.programs();
        const auto progIt = std::ranges::find_if(progs, [&](const ProgramSnapshot& p) { return p.name == slot->name; });
        if (progIt == progs.end()) throw Error("program '{}' has no compiled snapshot", slot->name);
        if (progIt->explicitPlacement) throw Error("program '{}' uses explicit compile options", slot->name);
        if (row >= progIt->triggers.size())
            throw Error("trigger row {} out of range [0, {})", row, progIt->triggers.size());
        const auto& trig = progIt->triggers[row];
        const std::string trimmed{detail::trim(dev)};
        if (!runtime_.hasDevice(trimmed)) throw Error("unknown device '{}'", trimmed);
        if (!trig.supportedDevices.empty() &&
            std::ranges::find(trig.supportedDevices, trimmed) == trig.supportedDevices.end())
            throw Error("trigger '{}' does not support device '{}'", trig.name, trimmed);

        mutatePlacementOnOwner(
            [&] {
                for (const auto& st : trig.stageNames)
                    runtime_.placement().setOpDevice(slot->name, st, trig.part, trimmed, /*forceKeep=*/true);
            },
            slot);
    });
    snapshots_.pullOnHost();
}

void Manager::close() {
    requestStop();
    commands_.call([this] {
        for (auto& [_, slot] : slots_) slot.compiled.close();
        slots_.clear();
        policy_ = nullptr;
        runtime_.setDetailedTimings(false);
        syncedCpus_.clear();
        syncedGpus_.clear();
        transferCost_ = {};
        hasTopology_ = false;
        runtime_.clearDevices();
        snapshots_.resetOwner();
    });
    snapshots_.resetHost();
}

void Manager::tickPolicyAndPublish() {
    const auto progs = runtime_.programs();
    const auto deviceIds = runtime_.deviceIds();
    PolicyAPI& active = policy_ ? *policy_ : fallbackPolicy_;
    PolicyOutput out;
    active.tick({.programs = progs, .devices = deviceIds, .transferCost = hasTopology_ ? &transferCost_ : nullptr},
                runtime_.placement(), out);
    runtime_.setDetailedTimings(out.wantDetailedTimings || timings_.load(std::memory_order_acquire));
    std::vector<std::string> slotNames;
    slotNames.reserve(slots_.size());
    for (const auto& [_, slot] : slots_) slotNames.push_back(slot.name);
    snapshots_.publishOnOwner(runtime_.devices(), runtime_.kernels(), out.programs, runtime_.placement(), progs,
                              slotNames);
}

void Manager::maintain() {
    if (!commands_.serving()) commands_.call([this] { tickPolicyAndPublish(); });
    snapshots_.pullOnHost();
}

} // namespace Compute
