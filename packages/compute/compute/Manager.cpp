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
    void update(Flow flow) override {
        if (!alive_.expired()) manager_.updateProgram(id_, std::move(flow));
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

ProgramHandle Manager::createProgram(std::string name, Flow flow) {
    const uint64_t id = nextProgramId_.fetch_add(1, std::memory_order_relaxed);
    commands_.call([this, id, name = std::move(name), flow = std::move(flow)]() mutable {
        slots_.emplace(id, ProgramSlot{.name = std::move(name), .flow = std::move(flow), .dirtyFlow = true});
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
    return ProgramHandle{std::make_unique<ProgramControl>(*this, alive_, id)};
}

void Manager::updateProgram(uint64_t id, Flow flow) {
    commands_.call([this, id, flow = std::move(flow)]() mutable {
        auto it = slots_.find(id);
        if (it == slots_.end()) return;
        it->second.compiled.close();
        it->second.flow = std::move(flow);
        it->second.dirtyFlow = true;
        tickPolicyAndPublish();
    });
    if (!commands_.serving()) snapshots_.pullOnHost();
}

void Manager::stepProgram(uint64_t id) {
    commands_.call([this, id] {
        auto it = slots_.find(id);
        if (it == slots_.end()) throw Error("unknown compute program {}", id);
        auto& slot = it->second;
        if (!slot.flow.ptr() || !hasExecutableOps(*slot.flow.ptr()))
            throw Error("program '{}' has no executable ops", slot.name);
        if (slot.dirtyFlow) {
            slot.compiled.close();
            slot.compiled = runtime_.compile(slot.name, slot.flow);
            slot.dirtyFlow = false;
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
    if (!firstHost.empty()) runtime_.placement().ensureDefaultRule(firstHost);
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

void Manager::editPlacement(std::function<void(PlacementTable&)> fn) {
    if (!fn) return;
    commands_.call([this, fn = std::move(fn)] {
        fn(runtime_.placement());
        tickPolicyAndPublish();
    });
    snapshots_.pullOnHost();
}

void Manager::setProgramDataMaxBuffers(std::string_view nodeName, size_t row, int64_t maxBuffers) {
    if (maxBuffers < 1) throw Error("max_buffers must be >= 1, got {}", maxBuffers);
    commands_.call([this, key = std::string(nodeName), row, limit = static_cast<size_t>(maxBuffers)] {
        for (auto& [_, slot] : slots_) {
            if (sanitizeProgramNodeName(slot.name) != key) continue;
            slot.compiled.setResourceMaxBuffers(row, limit);
            tickPolicyAndPublish();
            return;
        }
        throw Error("unknown compute program '{}'", key);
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
