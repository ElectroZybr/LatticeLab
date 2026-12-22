#include "Program.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <lattice-tools/Exception.hpp>
#include <map>
#include <set>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer-wgpu/Storage.hpp>

namespace Parallel::Hybrid {

using Error = Lattice::Exception<Program>;

namespace {

double elapsedUs(std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end) noexcept {
    return std::chrono::duration<double, std::micro>(end - start).count();
}

void writeCpuBytesToGpu(::Wgpu::Device& device, ::Wgpu::Buffer& dst, std::span<const std::byte> src) {
    const size_t whole = src.size() & ~size_t{3};
    if (whole > 0) device.writeBuffer(dst, 0, src.first(whole));
    if (whole < src.size()) {
        std::array<std::byte, 4> tail{};
        std::copy(src.begin() + static_cast<std::ptrdiff_t>(whole), src.end(), tail.begin());
        device.writeBuffer(dst, whole, std::span<const std::byte>{tail});
    }
}

void readGpuBytesToCpu(::Wgpu::Device& device, ::Wgpu::Buffer& src, uint64_t logicalBytes, std::span<std::byte> dst) {
    if (logicalBytes == 0) return;
    const uint64_t padded = Transfer::Wgpu::paddedBytes(logicalBytes);
    if (logicalBytes == padded && dst.size() >= logicalBytes) {
        device.readBuffer(src, 0, dst.first(logicalBytes));
        return;
    }
    std::vector<std::byte> tmp(padded);
    device.readBuffer(src, 0, tmp);
    std::memcpy(dst.data(), tmp.data(), std::min<size_t>(dst.size(), static_cast<size_t>(logicalBytes)));
}

} // namespace

Program::Program(Data::Table& table, Transfer::DomainAPI& cpuMemory, const Tasks::Team& team,
                 std::optional<GpuTarget> gpu, PlacementTable* placement, ProgramTable* programTable)
    : table_(table), cpuMemory_(cpuMemory), team_(team), gpu_(std::move(gpu)), placement_(placement),
      programTable_(programTable) {
    if (gpu_ && gpu_->device.has(::Wgpu::Feature::Timestamps))
        gpuTimer_ = std::make_unique<::Wgpu::Timer>(gpu_->device, 1024, "parallel/step");
}

Program::~Program() { close(); }

void Program::cancel() { cancelled_.store(true, std::memory_order_release); }

void Program::close() {
    cancel();
    {
        std::lock_guard obsLock(observerMutex_);
        observer_ = {};
    }
    externalWantFresh_.store(false, std::memory_order_release);
    std::lock_guard lock(mutex_);
    planner_ = nullptr;
    gpuHeaderCache_.clear();
    gpuTimer_.reset();
}

bool Program::latestSnapshot(SchedulableAPI::Snapshot& out) const {
    std::lock_guard lock(snapshotMutex_);
    if (!hasSnapshot_) return false;
    out = latestSnapshot_;
    return true;
}

void Program::setWantFreshTimings(bool want) noexcept { externalWantFresh_.store(want, std::memory_order_release); }

void Program::setObserver(SchedulableAPI::Observer observer) {
    std::lock_guard lock(observerMutex_);
    observer_ = std::move(observer);
}

std::vector<std::string> Program::deviceNames() const {
    if (gpu_) return {"cpu0", "gpu0"};
    return {"cpu0"};
}

void Program::setRebalancer(Rebalancer rebalancer) {
    std::lock_guard lock(mutex_);
    rebalancer_ = std::move(rebalancer);
    stale_ = true;
}

void Program::setPlanner(PlannerAPI* planner) {
    std::lock_guard lock(mutex_);
    planner_ = planner;
}

void Program::computeStageNamesLocked() {
    stageNames_.clear();
    stageNames_.reserve(stages_.size());
    plannerStages_.clear();
    plannerStages_.reserve(stages_.size());
    for (size_t s = 0; s < stages_.size(); ++s) {
        const auto& stage = stages_[s];
        std::string name = !stage.name.empty() ? stage.name
                                               : (stage.model && !stage.model->stageName().empty()
                                                      ? std::string(stage.model->stageName())
                                                      : std::format("stage{}", s));
        PlannerStageInfo info;
        info.name = name;
        if (stage.opaque) {
            info.barrierReads = stage.barrierReads;
            info.publishReads = stage.publishReads;
        } else if (stage.model) {
            info.access = stage.model->access();
            if (stage.cpu) info.supportedDevices.push_back(0u);
            if (gpu_ && stage.gpu) info.supportedDevices.push_back(1u);
        }
        stageNames_.push_back(std::move(name));
        plannerStages_.push_back(std::move(info));
    }
}

void Program::setStages(std::vector<Stage> stages) {
    for (const auto& stage : stages)
        if (!stage.opaque && (!stage.model || !stage.cpu)) throw Error("a stage without a model or a CPU kernel");
    std::lock_guard lock(mutex_);
    stages_ = std::move(stages);
    computeStageNamesLocked();
    stale_ = true;
    if (!stages_.empty()) {
        const auto rules = placement_ ? placement_->rules() : std::vector<PlacementRule>{};
        const uint64_t placementVer = placement_ ? placement_->version() : 0;
        if (rebalancer_) rebalancer_(rules, stageNames_);
        const auto context = collectBuildContext();
        rebuildLocked(context, placementVer);
    } else {
        program_ = {};
        if (programTable_) programTable_->update(program_, stageNames_, deviceNames(), {});
        stale_ = false;
    }
}

BuildContext Program::collectBuildContext() {
    BuildContext context;
    for (uint32_t part = 0; part < table_.count(); ++part) {
        if (table_.rows(part) > 0) context.activeParts.push_back(part);
    }
    std::set<std::type_index> watchedFields;
    for (const auto& stage : stages_) {
        if (stage.opaque) {
            for (const auto& r : stage.barrierReads) watchedFields.insert(r.field);
            for (const auto& r : stage.publishReads) watchedFields.insert(r.field);
        } else if (stage.model) {
            const auto access = stage.model->access();
            for (const auto& r : access.reads) watchedFields.insert(r.field);
            for (const auto& w : access.writes) watchedFields.insert(w.field);
        }
    }
    const auto gpuDomain = gpu_ ? std::optional{gpu_->memory.provider().domain()} : std::nullopt;
    for (const auto& fieldType : watchedFields) {
        if (!table_.find(fieldType)) continue;
        for (const uint32_t part : context.activeParts) {
            auto& versions = table_.field(fieldType, part);
            if (const auto snap = versions.source().latest()) {
                const uint32_t owner = (gpuDomain && snap->domain() == *gpuDomain) ? 1u : 0u;
                std::vector<uint32_t> devs{owner};
                if (owner == 0u && gpu_ && versions.resident(*snap, gpu_->memory))
                    devs.push_back(1u);
                else if (owner == 1u && versions.resident(*snap, cpuMemory_))
                    devs.push_back(0u);
                context.resident.emplace(FieldPartKey{fieldType, part}, std::move(devs));
            }
        }
    }
    return context;
}

void Program::rebuildLocked(const BuildContext& context, uint64_t placementVersion) {
    const auto rules = placement_ ? placement_->rules() : std::vector<PlacementRule>{};
    std::vector<StageBuildSpec> specs;
    specs.reserve(stages_.size());
    computeStageNamesLocked();

    for (size_t s = 0; s < stages_.size(); ++s) {
        const auto& stage = stages_[s];
        const std::string& name = stageNames_[s];
        if (stage.opaque) {
            specs.push_back({.name = name,
                             .access = std::nullopt,
                             .barrierReads = stage.barrierReads,
                             .publishReads = stage.publishReads,
                             .partDevices = {},
                             .barrierDevice = 0});
            continue;
        }
        std::vector<uint32_t> partDevices(table_.count(), 0u);
        for (const uint32_t part : context.activeParts) {
            const std::string dev = resolvePlacement(rules, name, part, "cpu0");
            if (dev == "cpu0") {
                if (!stage.cpu) throw Error("Stage '{}' has no CPU kernel", name);
                partDevices[part] = 0u;
            } else if (dev == "gpu0") {
                if (!gpu_) throw Error("Stage '{}' placed on 'gpu0', but no GPU device is available", name);
                if (!stage.gpu) throw Error("Stage '{}' has no GPU kernel", name);
                partDevices[part] = 1u;
            } else {
                throw Error("Unknown device '{}' in placement for stage '{}'", dev, name);
            }
        }
        specs.push_back({.name = name,
                         .access = stage.model->access(),
                         .barrierReads = {},
                         .publishReads = {},
                         .partDevices = std::move(partDevices),
                         .barrierDevice = 0});
    }

    program_ = Parallel::build(specs, table_.count(), context);
    fieldBufferBytes_.clear();
    for (const auto& stage : stages_) {
        const auto recordField = [&](std::type_index field) {
            if (fieldBufferBytes_.contains(field)) return;
            if (const auto id = table_.find(field)) fieldBufferBytes_.emplace(field, table_.schema(*id).bytes());
        };
        if (stage.opaque) {
            for (const auto& r : stage.barrierReads) recordField(r.field);
            for (const auto& r : stage.publishReads) recordField(r.field);
        } else if (stage.model) {
            const auto access = stage.model->access();
            for (const auto& r : access.reads) recordField(r.field);
            for (const auto& w : access.writes) recordField(w.field);
        }
    }
    const size_t n = program_.instructions.size();
    dependents_.assign(n, {});
    for (size_t idx = 0; idx < n; ++idx) {
        for (const uint32_t dep : program_.instructions[idx].after) {
            if (dep < dependents_.size()) dependents_[dep].push_back(uint32_t(idx));
        }
    }
    feedsGpu_.assign(n, false);
    for (size_t idx = n; idx-- > 0;) {
        const auto& inst = program_.instructions[idx];
        bool feeds = (inst.kind == InstructionKind::Run && inst.device == 1u);
        for (const uint32_t child : dependents_[idx]) {
            if (feedsGpu_[child]) {
                feeds = true;
                break;
            }
        }
        feedsGpu_[idx] = feeds;
    }
    hasGpuTimings_ = false;
    lastMeasuredTimingsUs_.assign(n, 0.0);
    hasMeasuredTiming_.assign(n, 0);
    if (gpu_ && gpu_->device.has(::Wgpu::Feature::Timestamps))
        gpuTimer_ = std::make_unique<::Wgpu::Timer>(gpu_->device, 1024, "parallel/step");
    builtContext_ = context;
    builtPlacementVersion_ = placementVersion;
    stale_ = false;
    if (programTable_) {
        std::vector<double> zeros(program_.instructions.size(), 0.0);
        programTable_->update(program_, stageNames_, deviceNames(), zeros);
    }
}

void Program::ensureGpuHeader(std::type_index fieldType, uint32_t part, Transfer::WriteLease& gpuWrite) {
    if (!gpu_) return;
    const auto fieldId = table_.find(fieldType);
    if (!fieldId) return;
    const auto& schema = table_.schema(*fieldId);
    const size_t rows = table_.rows(part);
    const uint64_t schemaKey = schema.key();
    auto& buf = Transfer::Wgpu::buffer(gpuWrite);
    const WGPUBuffer native = buf.native();
    if (const auto it = gpuHeaderCache_.find(native);
        it != gpuHeaderCache_.end() && it->second.first == schemaKey && it->second.second == rows) {
        return;
    }
    const Data::FieldSchema::Header header{
        uint32_t(rows), uint32_t(schema.capacity), uint32_t(schema.columns.size()), 0, schemaKey, 0};
    gpu_->device.writeBuffer(buf, schema.header(), std::as_bytes(std::span(&header, 1)));
    gpuHeaderCache_[native] = {schemaKey, rows};
}

void Program::run() {
    std::lock_guard lock(mutex_);
    if (cancelled_.load(std::memory_order_acquire) || stages_.empty()) return;

    const uint64_t placementVer = placement_ ? placement_->version() : 0;
    if (rebalancer_ && (stale_ || placementVer != builtPlacementVersion_)) {
        const auto rules = placement_ ? placement_->rules() : std::vector<PlacementRule>{};
        rebalancer_(rules, stageNames_);
    }
    const auto currentContext = collectBuildContext();
    if (stale_ || placementVer != builtPlacementVersion_ || currentContext != builtContext_)
        rebuildLocked(currentContext, placementVer);

    const size_t instCount = program_.instructions.size();
    std::vector<double> timingsUs(instCount, 0.0);

    // Count references per (producer, field) and per StepStart (field, part) so temporary
    // and start versions are released as soon as their last consumer finishes.
    using ProducerFieldKey = std::pair<uint32_t, std::type_index>;
    std::map<ProducerFieldKey, uint32_t> remainingUses;
    std::map<FieldPartKey, uint32_t> remainingStartUses;
    for (const auto& inst : program_.instructions) {
        for (const auto& in : inst.inputs) {
            if (in.producer == Input::StepStart)
                ++remainingStartUses[{in.name.field, in.part}];
            else
                ++remainingUses[{in.producer, in.name.field}];
        }
    }

    std::map<std::tuple<std::type_index, uint32_t, Transfer::DomainId>, Transfer::Snapshot> stepStartSnaps;
    const auto captureStartSnap = [&](const Name& fieldName, uint32_t part, Transfer::DomainAPI& domain) {
        const auto domId = domain.provider().domain();
        const std::tuple<std::type_index, uint32_t, Transfer::DomainId> key{fieldName.field, part, domId};
        if (stepStartSnaps.contains(key)) return;
        auto& versions = table_.field(fieldName.field, part);
        const auto latest = versions.source().latest();
        if (!latest) throw Error("field '{}' of part {} has no version yet", fieldName.text, part);
        if (auto local = versions.find(*latest, domain))
            stepStartSnaps.emplace(key, std::move(*local));
        else
            stepStartSnaps.emplace(key, *latest);
    };
    for (const auto& inst : program_.instructions) {
        if (inst.kind == InstructionKind::Copy && inst.copyProducer == Input::StepStart) {
            Transfer::DomainAPI& srcDomain = (inst.fromDevice == 1u) ? gpu_->memory : cpuMemory_;
            captureStartSnap(*inst.copyField, inst.part, srcDomain);
            continue;
        }
        if (inst.kind != InstructionKind::Run) continue;
        Transfer::DomainAPI& runDomain = (inst.device == 1u) ? gpu_->memory : cpuMemory_;
        for (const auto& in : inst.inputs) {
            if (in.producer == Input::StepStart) captureStartSnap(in.name, in.part, runDomain);
        }
    }

    std::vector<std::map<std::type_index, Transfer::Snapshot>> producedSnaps(instCount);
    std::vector<std::optional<Transfer::ReadLease>> copiedLeases(instCount);
    std::vector<bool> prepared(stages_.size(), false);

    const auto resolveSnapshot = [&](std::type_index field, uint32_t part, uint32_t producer,
                                     Transfer::DomainAPI& domain) -> Transfer::Snapshot {
        if (producer == Input::StepStart) {
            const auto domId = domain.provider().domain();
            const std::tuple<std::type_index, uint32_t, Transfer::DomainId> key{field, part, domId};
            if (const auto it = stepStartSnaps.find(key); it != stepStartSnaps.end()) {
                if (it->second.domain() == domId) return it->second;
                if (auto local = table_.field(field, part).find(it->second, domain)) return *local;
            }
            throw Error("field '{}' of part {} StepStart is not resident in domain {}", field.name(), part,
                        domId.value);
        }
        const auto& map = producedSnaps.at(producer);
        const auto it = map.find(field);
        if (it == map.end())
            throw Error("missing produced snapshot for field '{}' at instruction {}", field.name(), producer);
        return it->second;
    };

    const auto releaseConsumedOne = [&](size_t idx) {
        for (const auto& in : program_.instructions[idx].inputs) {
            if (in.producer == Input::StepStart) {
                const FieldPartKey startKey{in.name.field, in.part};
                const auto it = remainingStartUses.find(startKey);
                if (it != remainingStartUses.end() && --it->second == 0) {
                    std::erase_if(stepStartSnaps, [&](const auto& entry) {
                        return std::get<0>(entry.first) == in.name.field && std::get<1>(entry.first) == in.part;
                    });
                }
                continue;
            }
            const ProducerFieldKey key{in.producer, in.name.field};
            const auto it = remainingUses.find(key);
            if (it != remainingUses.end() && --it->second == 0) {
                if (program_.instructions[in.producer].kind == InstructionKind::Copy)
                    copiedLeases[in.producer].reset();
                else
                    producedSnaps[in.producer].erase(in.name.field);
            }
        }
    };

    enum class InstState : uint8_t { Pending, SubmittedGpu, Done };
    std::vector<InstState> instState(instCount, InstState::Pending);
    size_t doneCount = 0;

    SchedulableAPI::Observer stepObserver;
    {
        std::lock_guard obsLock(observerMutex_);
        stepObserver = observer_;
    }

    const auto stepNow = std::chrono::steady_clock::now();
    const bool plannerWantsFresh =
        externalWantFresh_.load(std::memory_order_acquire) || (planner_ && planner_->wantsFreshTimings());
    const bool measureGpu =
        gpuTimer_ && gpuTimer_->available() &&
        (programTable_ != nullptr || planner_ != nullptr || bool(stepObserver) || plannerWantsFresh) &&
        (plannerWantsFresh || !hasGpuTimings_ || (stepNow - lastGpuMeasureAt_) >= std::chrono::milliseconds(50));

    std::vector<size_t> inFlightGpuInsts;
    std::deque<Transfer::ReadLease> inFlightGpuPins;
    std::chrono::steady_clock::time_point gpuBatchWallStart{};
    bool gpuTimerUsedInBatch = false;
    bool anyGpuTimerMeasured = false;

    const auto flushGpu = [&]() {
        if (inFlightGpuInsts.empty()) return;
        gpu_->device.wait();
        const auto wallEnd = std::chrono::steady_clock::now();
        if (gpuTimerUsedInBatch && gpuTimer_) {
            std::vector<::Wgpu::Timer::Interval> intervals;
            for (const auto& iv : gpuTimer_->read())
                if (iv.count > 0) intervals.push_back(iv);
            std::vector<uint32_t> distinctStages;
            std::map<uint32_t, size_t> stageCounts;
            for (const size_t k : inFlightGpuInsts) {
                const auto& gInst = program_.instructions[k];
                if (table_.rows(gInst.part) == 0) continue;
                if (!stageCounts.contains(gInst.stage)) distinctStages.push_back(gInst.stage);
                ++stageCounts[gInst.stage];
            }
            if (intervals.size() == distinctStages.size()) {
                anyGpuTimerMeasured = true;
                std::map<uint32_t, double> perStageInstUs;
                for (size_t m = 0; m < distinctStages.size(); ++m) {
                    const uint32_t st = distinctStages[m];
                    perStageInstUs[st] = (intervals[m].nanoseconds * 1e-3) / static_cast<double>(stageCounts[st]);
                }
                for (const size_t k : inFlightGpuInsts) {
                    const auto& gInst = program_.instructions[k];
                    const double us = table_.rows(gInst.part) > 0 ? perStageInstUs[gInst.stage] : 0.0;
                    timingsUs[k] = us;
                    if (k < lastMeasuredTimingsUs_.size()) {
                        lastMeasuredTimingsUs_[k] = us;
                        hasMeasuredTiming_[k] = 1;
                    }
                }
            } else {
                const double perInst =
                    elapsedUs(gpuBatchWallStart, wallEnd) / static_cast<double>(inFlightGpuInsts.size());
                for (const size_t k : inFlightGpuInsts) {
                    timingsUs[k] = perInst;
                    if (k < lastMeasuredTimingsUs_.size()) {
                        lastMeasuredTimingsUs_[k] = perInst;
                        hasMeasuredTiming_[k] = 1;
                    }
                }
            }
        } else if (hasGpuTimings_ && lastMeasuredTimingsUs_.size() == instCount) {
            const double fallback =
                elapsedUs(gpuBatchWallStart, wallEnd) / static_cast<double>(inFlightGpuInsts.size());
            for (const size_t k : inFlightGpuInsts)
                timingsUs[k] = hasMeasuredTiming_[k] ? lastMeasuredTimingsUs_[k] : fallback;
        } else {
            const double perInst = elapsedUs(gpuBatchWallStart, wallEnd) / static_cast<double>(inFlightGpuInsts.size());
            for (const size_t k : inFlightGpuInsts) timingsUs[k] = perInst;
        }

        inFlightGpuPins.clear();
        for (const size_t k : inFlightGpuInsts) {
            instState[k] = InstState::Done;
            ++doneCount;
            releaseConsumedOne(k);
        }
        inFlightGpuInsts.clear();
        gpuTimerUsedInBatch = false;
    };

    const auto isReadyHost = [&](size_t idx) -> bool {
        if (instState[idx] != InstState::Pending) return false;
        const auto& inst = program_.instructions[idx];
        if (inst.kind == InstructionKind::Run && inst.device == 1u) return false;
        for (const uint32_t dep : inst.after)
            if (instState[dep] != InstState::Done) return false;
        return true;
    };

    const auto isReadyGpu = [&](size_t idx) -> bool {
        if (instState[idx] != InstState::Pending) return false;
        const auto& inst = program_.instructions[idx];
        if (inst.kind != InstructionKind::Run || inst.device != 1u) return false;
        for (const uint32_t dep : inst.after)
            if (instState[dep] == InstState::Pending) return false;
        return true;
    };

    const auto runHostCopy = [&](size_t idx) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto& inst = program_.instructions[idx];
        const Name& fieldName = *inst.copyField;
        auto& versions = table_.field(fieldName.field, inst.part);
        Transfer::DomainAPI& srcDomain = (inst.fromDevice == 1u) ? gpu_->memory : cpuMemory_;
        const auto srcSnap = resolveSnapshot(fieldName.field, inst.part, inst.copyProducer, srcDomain);

        if (inst.fromDevice == inst.device) {
            copiedLeases[idx].emplace(srcSnap.read());
        } else {
            if ((inst.fromDevice == 1u || inst.device == 1u) && !gpu_)
                throw Error("GPU Copy instruction '{}' without a GPU target", fieldName.text);
            Transfer::DomainAPI& dstDomain = (inst.device == 1u) ? gpu_->memory : cpuMemory_;
            auto dstWrite = versions.write(dstDomain);
            if (!dstWrite)
                throw Error("no free {} buffer for field '{}' of part {}", inst.device == 1u ? "GPU" : "CPU",
                            fieldName.text, inst.part);

            if (inst.fromDevice == 0u && inst.device == 1u) {
                const auto srcRead = srcSnap.read();
                const auto srcBytes = Transfer::Cpu::map(srcRead);
                writeCpuBytesToGpu(gpu_->device, Transfer::Wgpu::buffer(*dstWrite), srcBytes);
                gpuHeaderCache_.erase(Transfer::Wgpu::buffer(*dstWrite).native());
            } else if (inst.fromDevice == 1u && inst.device == 0u) {
                const auto srcRead = srcSnap.read();
                auto& srcBuf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(srcRead));
                const uint64_t logical = srcSnap.layout().bytes;
                const auto fieldId = table_.find(fieldName.field);
                if (fieldId) {
                    const auto& schema = table_.schema(*fieldId);
                    readGpuBytesToCpu(gpu_->device, srcBuf, schema.header(), Transfer::Cpu::map(*dstWrite));
                    Data::Cpu::columns(*dstWrite, schema).setRows(table_.rows(inst.part));
                } else {
                    readGpuBytesToCpu(gpu_->device, srcBuf, logical, Transfer::Cpu::map(*dstWrite));
                }
            } else {
                throw Error("unsupported Copy direction {} -> {}", inst.fromDevice, inst.device);
            }

            if (inst.publishCopy) {
                auto pubSnap = versions.publish(std::move(*dstWrite));
                if (remainingUses.contains({uint32_t(idx), fieldName.field})) copiedLeases[idx].emplace(pubSnap.read());
            } else {
                auto cachedSnap = versions.place(srcSnap, std::move(*dstWrite));
                if (remainingUses.contains({uint32_t(idx), fieldName.field}))
                    copiedLeases[idx].emplace(cachedSnap.read());
            }
        }

        const auto t1 = std::chrono::steady_clock::now();
        timingsUs[idx] = elapsedUs(t0, t1);
        instState[idx] = InstState::Done;
        ++doneCount;
        releaseConsumedOne(idx);
    };

    const auto runCpuStage = [&](size_t idx) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto& inst = program_.instructions[idx];
        auto& stage = stages_[inst.stage];
        if (!prepared[inst.stage]) {
            stage.model->prepare();
            prepared[inst.stage] = true;
        }
        Cpu::PartIo io{inst.part, table_.rows(inst.part)};
        std::vector<Transfer::ReadLease> reads;
        reads.reserve(inst.inputs.size());
        for (const auto& input : inst.inputs) {
            if (input.producer != Input::StepStart &&
                program_.instructions[input.producer].kind == InstructionKind::Copy) {
                io.input(input.name.tag, input.part, *copiedLeases[input.producer], table_.rows(input.part));
            } else {
                const auto& lease = reads.emplace_back(
                    resolveSnapshot(input.name.field, input.part, input.producer, cpuMemory_).read());
                io.input(input.name.tag, input.part, lease, table_.rows(input.part));
            }
        }
        std::vector<Transfer::WriteLease> writes;
        writes.reserve(inst.outputs.size());
        for (const auto& output : inst.outputs) {
            auto write = table_.field(output.field, inst.part).write(cpuMemory_);
            if (!write) throw Error("no free CPU buffer for field '{}' of part {}", output.text, inst.part);
            io.output(output.tag, writes.emplace_back(std::move(*write)));
        }
        Cpu::run(team_, *stage.cpu, io);
        for (size_t o = 0; o < writes.size(); ++o) {
            auto snap = table_.field(inst.outputs[o].field, inst.part).publish(std::move(writes[o]));
            producedSnaps[idx].emplace(inst.outputs[o].field, std::move(snap));
        }
        reads.clear();
        const auto t1 = std::chrono::steady_clock::now();
        timingsUs[idx] = elapsedUs(t0, t1);
        instState[idx] = InstState::Done;
        ++doneCount;
        releaseConsumedOne(idx);
    };

    const auto runOpaque = [&](size_t idx) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto& inst = program_.instructions[idx];
        stages_[inst.stage].opaque->run();
        const auto t1 = std::chrono::steady_clock::now();
        timingsUs[idx] = elapsedUs(t0, t1);
        instState[idx] = InstState::Done;
        ++doneCount;
        releaseConsumedOne(idx);
    };

    while (doneCount < instCount) {
        if (cancelled_.load(std::memory_order_acquire)) {
            flushGpu();
            return;
        }

        // Priority 1: drain ready host feeders (CPU runs / CPU->GPU uploads) that unlock GPU instructions
        // so all currently reachable GPU work can be batched into a single CommandList.
        bool didWork = false;
        bool drainedGpuFeeders = true;
        while (drainedGpuFeeders) {
            drainedGpuFeeders = false;
            for (size_t idx = 0; idx < instCount; ++idx) {
                const auto kind = program_.instructions[idx].kind;
                if (kind == InstructionKind::Barrier || kind == InstructionKind::Publish || !feedsGpu_[idx] ||
                    !isReadyHost(idx))
                    continue;
                if (kind == InstructionKind::Copy)
                    runHostCopy(idx);
                else
                    runCpuStage(idx);
                didWork = true;
                drainedGpuFeeders = true;
            }
        }

        // Priority 2: submit a non-blocking GPU batch when no GPU batch is currently in flight.
        if (gpu_ && inFlightGpuInsts.empty()) {
            ::Wgpu::CommandList commands{gpu_->device};
            std::set<std::pair<Wgpu::KernelAPI*, uint32_t>> usedUniformSlots;
            size_t recorded = 0;

            bool addedInPass = true;
            while (addedInPass) {
                addedInPass = false;
                for (size_t idx = 0; idx < instCount; ++idx) {
                    if (!isReadyGpu(idx)) continue;
                    const auto& gInst = program_.instructions[idx];
                    Wgpu::KernelAPI* kernel = stages_[gInst.stage].gpu;
                    if (recorded > 0 && usedUniformSlots.contains({kernel, gInst.part})) continue;

                    if (!prepared[gInst.stage]) {
                        stages_[gInst.stage].model->prepare();
                        prepared[gInst.stage] = true;
                    }

                    std::vector<Transfer::WriteLease> outLeases;
                    outLeases.reserve(gInst.outputs.size());
                    bool poolFull = false;
                    for (const auto& out : gInst.outputs) {
                        auto write = table_.field(out.field, gInst.part).write(gpu_->memory);
                        if (!write) {
                            poolFull = true;
                            break;
                        }
                        outLeases.push_back(std::move(*write));
                    }
                    if (poolFull) {
                        if (recorded > 0) continue;
                        throw Error("no free GPU buffer for stage '{}' part {}", stageNames_[gInst.stage], gInst.part);
                    }

                    for (size_t o = 0; o < outLeases.size(); ++o)
                        ensureGpuHeader(gInst.outputs[o].field, gInst.part, outLeases[o]);

                    Wgpu::PartIo io{gInst.part, table_.rows(gInst.part)};
                    for (const auto& input : gInst.inputs) {
                        if (input.producer != Input::StepStart &&
                            program_.instructions[input.producer].kind == InstructionKind::Copy) {
                            io.input(input.name.tag, input.part, *copiedLeases[input.producer],
                                     table_.rows(input.part));
                        } else {
                            const auto& lease = inFlightGpuPins.emplace_back(
                                resolveSnapshot(input.name.field, input.part, input.producer, gpu_->memory).read());
                            io.input(input.name.tag, input.part, lease, table_.rows(input.part));
                        }
                    }
                    for (size_t o = 0; o < outLeases.size(); ++o) io.output(gInst.outputs[o].tag, outLeases[o]);

                    if (measureGpu) {
                        auto* prevTimer = kernel->timer;
                        kernel->timer = gpuTimer_.get();
                        kernel->record(commands, io);
                        kernel->timer = prevTimer;
                        if (table_.rows(gInst.part) > 0) gpuTimerUsedInBatch = true;
                    } else {
                        kernel->record(commands, io);
                    }

                    for (size_t o = 0; o < outLeases.size(); ++o) {
                        auto snap = table_.field(gInst.outputs[o].field, gInst.part).publish(std::move(outLeases[o]));
                        producedSnaps[idx].emplace(gInst.outputs[o].field, snap);
                        inFlightGpuPins.emplace_back(snap.read());
                    }
                    usedUniformSlots.insert({kernel, gInst.part});
                    instState[idx] = InstState::SubmittedGpu;
                    inFlightGpuInsts.push_back(idx);
                    ++recorded;
                    addedInPass = true;
                }
            }

            if (recorded > 0) {
                gpuBatchWallStart = std::chrono::steady_clock::now();
                commands.submit();
                didWork = true;
            }
        }

        // Priority 3: run ready host work concurrently while the submitted GPU batch executes.
        std::optional<size_t> nextHost;
        std::optional<size_t> nextBarrier;
        for (size_t idx = 0; idx < instCount; ++idx) {
            if (!isReadyHost(idx)) continue;
            if (program_.instructions[idx].kind == InstructionKind::Barrier) {
                if (!nextBarrier) nextBarrier = idx;
            } else {
                nextHost = idx;
                break;
            }
        }
        if (nextHost) {
            const auto kind = program_.instructions[*nextHost].kind;
            if (kind == InstructionKind::Copy)
                runHostCopy(*nextHost);
            else if (kind == InstructionKind::Publish)
                runOpaque(*nextHost);
            else
                runCpuStage(*nextHost);
            continue;
        }
        if (nextBarrier) {
            runOpaque(*nextBarrier);
            continue;
        }

        // Priority 4: wait for the in-flight GPU batch when no host work can proceed without it.
        if (!inFlightGpuInsts.empty()) {
            flushGpu();
            continue;
        }
        if (!didWork) throw Error("deadlock while executing step program");
    }

    if (measureGpu) {
        hasGpuTimings_ = true;
        lastGpuMeasureAt_ = stepNow;
    }

    if (programTable_) programTable_->update(program_, stageNames_, deviceNames(), timingsUs);

    const size_t partsCount = table_.count();
    std::vector<size_t> partRows(partsCount, 0);
    size_t totalRows = 0;
    for (size_t p = 0; p < partsCount; ++p) {
        partRows[p] = table_.rows(p);
        totalRows += partRows[p];
    }
    std::vector<std::string> devs = deviceNames();
    {
        std::lock_guard snapLock(snapshotMutex_);
        latestSnapshot_.stepSequence = ++stepSequence_;
        latestSnapshot_.partRows = partRows;
        latestSnapshot_.totalRows = totalRows;
        latestSnapshot_.deviceNames = devs;
        latestSnapshot_.stages = plannerStages_;
        latestSnapshot_.fieldBufferBytes = fieldBufferBytes_;
        latestSnapshot_.program = program_;
        latestSnapshot_.instructionTimingsUs = timingsUs;
        latestSnapshot_.gpuTimingsFresh = anyGpuTimerMeasured;
        hasSnapshot_ = true;
    }

    if (placement_ && (stepObserver || planner_)) {
        const StepObservation obs{
            .partRows = partRows,
            .totalRows = totalRows,
            .deviceNames = devs,
            .stages = plannerStages_,
            .fieldBufferBytes = &fieldBufferBytes_,
            .program = &program_,
            .instructionTimingsUs = timingsUs,
            .gpuTimingsFresh = anyGpuTimerMeasured,
        };
        if (stepObserver)
            stepObserver(obs, *placement_);
        else if (planner_)
            planner_->observe(obs, *placement_);
    }
}

} // namespace Parallel::Hybrid
