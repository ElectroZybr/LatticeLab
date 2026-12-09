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
#include <transfercpu/Storage.hpp>
#include <transferwgpu/Storage.hpp>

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
                 std::optional<GpuTarget> gpu, const PlacementTable* placement, ProgramTable* programTable)
    : table_(table), cpuMemory_(cpuMemory), team_(team), gpu_(std::move(gpu)), placement_(placement),
      programTable_(programTable) {}

Program::~Program() { close(); }

void Program::cancel() { cancelled_.store(true, std::memory_order_release); }

void Program::close() {
    cancel();
    std::lock_guard lock(mutex_);
    copyPools_.clear();
}

std::vector<std::string> Program::deviceNames() const {
    if (gpu_) return {"cpu0", "gpu0"};
    return {"cpu0"};
}

void Program::setStages(std::vector<Stage> stages) {
    for (const auto& stage : stages)
        if (!stage.opaque && (!stage.model || !stage.cpu)) throw Error("a stage without a model or a CPU kernel");
    std::lock_guard lock(mutex_);
    stages_ = std::move(stages);
    stale_ = true;
    if (!stages_.empty()) {
        const auto domains = collectInitialDomains();
        const uint64_t placementVer = placement_ ? placement_->version() : 0;
        rebuildLocked(domains, placementVer);
    } else {
        program_ = {};
        stageNames_.clear();
        if (programTable_) programTable_->update(program_, stageNames_, deviceNames(), {});
        stale_ = false;
    }
}

DomainMap Program::collectInitialDomains() {
    DomainMap domains;
    std::set<std::type_index> watchedFields;
    for (const auto& stage : stages_) {
        if (stage.opaque) {
            for (const auto& r : stage.barrierReads) watchedFields.insert(r.field);
        } else if (stage.model) {
            const auto access = stage.model->access();
            for (const auto& r : access.reads) watchedFields.insert(r.field);
            for (const auto& w : access.writes) watchedFields.insert(w.field);
        }
    }
    const auto gpuDomain = gpu_ ? std::optional{gpu_->memory.provider().domain()} : std::nullopt;
    for (const auto& fieldType : watchedFields) {
        if (!table_.find(fieldType)) continue;
        for (uint32_t part = 0; part < table_.count(); ++part) {
            if (const auto snap = table_.field(fieldType, part).source().latest()) {
                const uint32_t dev = (gpuDomain && snap->domain() == *gpuDomain) ? 1u : 0u;
                domains.emplace(FieldPartKey{fieldType, part}, dev);
            }
        }
    }
    return domains;
}

void Program::rebuildLocked(const DomainMap& initialDomains, uint64_t placementVersion) {
    const auto rules = placement_ ? placement_->rules() : std::vector<PlacementRule>{};
    std::vector<StageBuildSpec> specs;
    specs.reserve(stages_.size());
    stageNames_.clear();
    stageNames_.reserve(stages_.size());

    for (size_t s = 0; s < stages_.size(); ++s) {
        const auto& stage = stages_[s];
        const std::string name = !stage.name.empty() ? stage.name
                                                     : (stage.model && !stage.model->stageName().empty()
                                                            ? std::string(stage.model->stageName())
                                                            : std::format("stage{}", s));
        stageNames_.push_back(name);
        if (stage.opaque) {
            specs.push_back({.name = name,
                             .access = std::nullopt,
                             .barrierReads = stage.barrierReads,
                             .partDevices = {},
                             .barrierDevice = 0});
            continue;
        }
        std::vector<uint32_t> partDevices(table_.count(), 0u);
        for (size_t part = 0; part < table_.count(); ++part) {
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
                         .partDevices = std::move(partDevices),
                         .barrierDevice = 0});
    }

    program_ = Parallel::build(specs, table_.count(), initialDomains);
    builtInitialDomains_ = initialDomains;
    builtPlacementVersion_ = placementVersion;
    stale_ = false;
    if (programTable_) {
        std::vector<double> zeros(program_.instructions.size(), 0.0);
        programTable_->update(program_, stageNames_, deviceNames(), zeros);
    }
}

Transfer::WriteLease Program::acquireCopyBuffer(uint32_t device, std::type_index field, uint32_t part,
                                                Transfer::Layout layout) {
    Transfer::StorageProviderAPI& provider = (device == 1u) ? gpu_->memory.provider() : cpuMemory_.provider();
    const CopyPoolKey key{device, field, part};
    auto it = copyPools_.find(key);
    if (it == copyPools_.end() || it->second->layout() != layout) {
        it = copyPools_
                 .insert_or_assign(
                     key, std::make_unique<Transfer::BufferPool>(provider, layout, Transfer::PoolLimits{.buffers = 4}))
                 .first;
    }
    if (auto lease = it->second->acquire()) return std::move(*lease);
    return provider.allocate(layout);
}

void Program::run() {
    std::lock_guard lock(mutex_);
    if (cancelled_.load(std::memory_order_acquire) || stages_.empty()) return;

    const auto currentDomains = collectInitialDomains();
    const uint64_t placementVer = placement_ ? placement_->version() : 0;
    if (stale_ || placementVer != builtPlacementVersion_ || currentDomains != builtInitialDomains_)
        rebuildLocked(currentDomains, placementVer);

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

    std::map<FieldPartKey, Transfer::Snapshot> stepStartSnaps;
    const auto captureStartSnap = [&](const Name& fieldName, uint32_t part) {
        const FieldPartKey key{fieldName.field, part};
        if (stepStartSnaps.contains(key)) return;
        const auto latest = table_.field(fieldName.field, part).source().latest();
        if (!latest) throw Error("field '{}' of part {} has no version yet", fieldName.text, part);
        stepStartSnaps.emplace(key, *latest);
    };
    for (const auto& inst : program_.instructions) {
        for (const auto& in : inst.inputs) {
            if (in.producer == Input::StepStart) captureStartSnap(in.name, in.part);
        }
    }

    std::vector<std::map<std::type_index, Transfer::Snapshot>> producedSnaps(instCount);
    std::vector<std::optional<Transfer::ReadLease>> copiedLeases(instCount);
    std::vector<bool> prepared(stages_.size(), false);

    const auto resolveSnapshot = [&](std::type_index field, uint32_t part, uint32_t producer) -> Transfer::Snapshot {
        if (producer == Input::StepStart) return stepStartSnaps.at({field, part});
        const auto& map = producedSnaps.at(producer);
        const auto it = map.find(field);
        if (it == map.end())
            throw Error("missing produced snapshot for field '{}' at instruction {}", field.name(), producer);
        return it->second;
    };

    const auto releaseConsumed = [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) {
            for (const auto& in : program_.instructions[k].inputs) {
                if (in.producer == Input::StepStart) {
                    const FieldPartKey startKey{in.name.field, in.part};
                    const auto it = remainingStartUses.find(startKey);
                    if (it != remainingStartUses.end() && --it->second == 0) stepStartSnaps.erase(startKey);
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
        }
    };

    size_t i = 0;
    while (i < instCount) {
        if (cancelled_.load(std::memory_order_acquire)) return;
        const auto& inst = program_.instructions[i];

        if (inst.kind == InstructionKind::Barrier) {
            const auto t0 = std::chrono::steady_clock::now();
            stages_[inst.stage].opaque->run();
            const auto t1 = std::chrono::steady_clock::now();
            timingsUs[i] = elapsedUs(t0, t1);
            releaseConsumed(i, i + 1);
            ++i;
            continue;
        }

        if (inst.kind == InstructionKind::Copy) {
            const auto t0 = std::chrono::steady_clock::now();
            const Name& fieldName = *inst.copyField;
            const auto srcSnap = resolveSnapshot(fieldName.field, inst.part, inst.copyProducer);

            if (inst.fromDevice == 0u && inst.device == 1u) {
                if (!gpu_) throw Error("Copy to gpu0 without a GPU target");
                const auto srcRead = srcSnap.read();
                const auto srcBytes = Transfer::Cpu::map(srcRead);
                auto dstWrite = acquireCopyBuffer(1u, fieldName.field, inst.part, srcSnap.layout());
                writeCpuBytesToGpu(gpu_->device, Transfer::Wgpu::buffer(dstWrite), srcBytes);
                auto gpuSnap = Transfer::Candidate{srcSnap, std::move(dstWrite)}.seal();
                copiedLeases[i].emplace(gpuSnap.read());
            } else if (inst.fromDevice == 1u && inst.device == 0u) {
                if (!gpu_) throw Error("Copy from gpu0 without a GPU target");
                const auto srcRead = srcSnap.read();
                auto& srcBuf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(srcRead));
                const uint64_t logical = srcSnap.layout().bytes;
                const auto fieldId = table_.find(fieldName.field);
                const auto readIntoCpu = [&](Transfer::WriteLease& write) {
                    if (fieldId) {
                        const auto& schema = table_.schema(*fieldId);
                        readGpuBytesToCpu(gpu_->device, srcBuf, schema.header(), Transfer::Cpu::map(write));
                        Data::Cpu::columns(write, schema).setRows(table_.rows(inst.part));
                    } else {
                        readGpuBytesToCpu(gpu_->device, srcBuf, logical, Transfer::Cpu::map(write));
                    }
                };
                if (inst.publishCopy) {
                    auto& versions = table_.field(fieldName.field, inst.part);
                    auto write = versions.write(cpuMemory_);
                    if (!write)
                        throw Error("no free CPU buffer to publish field '{}' of part {}", fieldName.text, inst.part);
                    readIntoCpu(*write);
                    auto pubSnap = versions.publish(std::move(*write));
                    if (remainingUses.contains({uint32_t(i), fieldName.field})) copiedLeases[i].emplace(pubSnap.read());
                } else {
                    auto dstWrite = acquireCopyBuffer(0u, fieldName.field, inst.part, srcSnap.layout());
                    readIntoCpu(dstWrite);
                    auto cpuSnap = Transfer::Candidate{srcSnap, std::move(dstWrite)}.seal();
                    copiedLeases[i].emplace(cpuSnap.read());
                }
            } else {
                copiedLeases[i].emplace(srcSnap.read());
            }

            const auto t1 = std::chrono::steady_clock::now();
            timingsUs[i] = elapsedUs(t0, t1);
            releaseConsumed(i, i + 1);
            ++i;
            continue;
        }

        if (inst.device == 0u) {
            const auto t0 = std::chrono::steady_clock::now();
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
                    const auto& lease =
                        reads.emplace_back(resolveSnapshot(input.name.field, input.part, input.producer).read());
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
                producedSnaps[i].emplace(inst.outputs[o].field, std::move(snap));
            }
            reads.clear();
            const auto t1 = std::chrono::steady_clock::now();
            timingsUs[i] = elapsedUs(t0, t1);
            releaseConsumed(i, i + 1);
            ++i;
            continue;
        }

        // Batch contiguous GPU Run instructions into minimal CommandList submissions.
        size_t batchEnd = i;
        while (batchEnd < instCount && program_.instructions[batchEnd].kind == InstructionKind::Run &&
               program_.instructions[batchEnd].device == 1u) {
            if (!prepared[program_.instructions[batchEnd].stage]) {
                stages_[program_.instructions[batchEnd].stage].model->prepare();
                prepared[program_.instructions[batchEnd].stage] = true;
            }
            ++batchEnd;
        }

        size_t cursor = i;
        while (cursor < batchEnd) {
            if (cancelled_.load(std::memory_order_acquire)) return;
            const size_t chunkStart = cursor;
            const auto t0 = std::chrono::steady_clock::now();
            std::deque<Transfer::ReadLease> batchPins;

            {
                ::Wgpu::CommandList commands{gpu_->device};
                std::set<std::pair<Wgpu::KernelAPI*, uint32_t>> usedUniformSlots;
                size_t recorded = 0;

                while (cursor < batchEnd) {
                    const auto& gInst = program_.instructions[cursor];
                    Wgpu::KernelAPI* kernel = stages_[gInst.stage].gpu;
                    if (recorded > 0 && usedUniformSlots.contains({kernel, gInst.part})) break;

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
                        if (recorded > 0) break;
                        throw Error("no free GPU buffer for stage '{}' part {}", stageNames_[gInst.stage], gInst.part);
                    }

                    Wgpu::PartIo io{gInst.part, table_.rows(gInst.part)};
                    for (const auto& input : gInst.inputs) {
                        if (input.producer != Input::StepStart &&
                            program_.instructions[input.producer].kind == InstructionKind::Copy) {
                            io.input(input.name.tag, input.part, *copiedLeases[input.producer],
                                     table_.rows(input.part));
                        } else {
                            const auto& lease = batchPins.emplace_back(
                                resolveSnapshot(input.name.field, input.part, input.producer).read());
                            io.input(input.name.tag, input.part, lease, table_.rows(input.part));
                        }
                    }
                    for (size_t o = 0; o < outLeases.size(); ++o) io.output(gInst.outputs[o].tag, outLeases[o]);

                    kernel->record(commands, io);

                    for (size_t o = 0; o < outLeases.size(); ++o) {
                        auto snap = table_.field(gInst.outputs[o].field, gInst.part).publish(std::move(outLeases[o]));
                        producedSnaps[cursor].emplace(gInst.outputs[o].field, snap);
                        batchPins.emplace_back(snap.read());
                    }
                    usedUniformSlots.insert({kernel, gInst.part});
                    ++recorded;
                    ++cursor;
                }

                commands.submit();
            }

            gpu_->device.wait();
            batchPins.clear();
            releaseConsumed(chunkStart, cursor);

            const auto t1 = std::chrono::steady_clock::now();
            const double perInst = elapsedUs(t0, t1) / static_cast<double>(cursor - chunkStart);
            for (size_t k = chunkStart; k < cursor; ++k) timingsUs[k] = perInst;
        }
        i = batchEnd;
    }

    if (programTable_) programTable_->update(program_, stageNames_, deviceNames(), timingsUs);
}

} // namespace Parallel::Hybrid
