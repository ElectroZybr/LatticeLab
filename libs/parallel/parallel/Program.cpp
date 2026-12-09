#include "Program.hpp"

#include <algorithm>
#include <map>
#include <tuple>

namespace Parallel {

namespace {

void normalizeAfter(std::vector<uint32_t>& after) {
    std::ranges::sort(after);
    after.erase(std::ranges::unique(after).begin(), after.end());
}

} // namespace

Program build(std::span<const StageBuildSpec> stages, size_t parts, const BuildContext& context) {
    Program program{.parts = parts};
    std::vector<uint32_t> activeParts;
    if (context.activeParts.empty()) {
        activeParts.reserve(parts);
        for (uint32_t part = 0; part < parts; ++part) activeParts.push_back(part);
    } else {
        activeParts.reserve(context.activeParts.size());
        for (const uint32_t part : context.activeParts)
            if (part < parts) activeParts.push_back(part);
        normalizeAfter(activeParts);
    }

    std::map<FieldPartKey, uint32_t> written;
    std::map<FieldPartKey, uint32_t> writtenDevice;
    using CopyKey = std::tuple<std::type_index, uint32_t, uint32_t, uint32_t>;
    std::map<CopyKey, uint32_t> copies;
    std::optional<uint32_t> fence;
    std::vector<uint32_t> since; // инструкции после последнего барьера

    const auto startSourceDevice = [&](const FieldPartKey& key) -> uint32_t {
        if (const auto it = context.resident.find(key); it != context.resident.end() && !it->second.empty())
            return it->second.front();
        return 0u;
    };

    const auto isResidentAtStart = [&](const FieldPartKey& key, uint32_t device) -> bool {
        if (const auto it = context.resident.find(key); it != context.resident.end() && !it->second.empty())
            return std::ranges::find(it->second, device) != it->second.end();
        return device == 0u;
    };

    const auto domainOf = [&](const FieldPartKey& key) -> uint32_t {
        if (const auto it = writtenDevice.find(key); it != writtenDevice.end()) return it->second;
        return startSourceDevice(key);
    };

    const auto ensureCopy = [&](uint32_t currentStage, const Name& fieldName, uint32_t part, uint32_t origProducer,
                                uint32_t srcDevice, uint32_t dstDevice, bool publishCopy) -> uint32_t {
        if (srcDevice == dstDevice) return origProducer;
        const CopyKey key{fieldName.field, part, origProducer, dstDevice};
        if (const auto existing = copies.find(key); existing != copies.end()) {
            if (publishCopy) {
                program.instructions[existing->second].publishCopy = true;
                written[{fieldName.field, part}] = existing->second;
                writtenDevice[{fieldName.field, part}] = dstDevice;
            }
            return existing->second;
        }
        Instruction copy{.kind = InstructionKind::Copy,
                         .stage = currentStage,
                         .part = part,
                         .barrier = false,
                         .device = dstDevice,
                         .fromDevice = srcDevice,
                         .copyField = fieldName,
                         .copyProducer = origProducer,
                         .publishCopy = publishCopy,
                         .inputs = {Input{fieldName, part, origProducer}},
                         .outputs = {fieldName}};
        if (origProducer != Input::StepStart) copy.after.push_back(origProducer);
        if (fence) copy.after.push_back(*fence);
        normalizeAfter(copy.after);
        const auto copyIdx = uint32_t(program.instructions.size());
        program.instructions.push_back(std::move(copy));
        since.push_back(copyIdx);
        copies.emplace(key, copyIdx);
        if (publishCopy) {
            written[{fieldName.field, part}] = copyIdx;
            writtenDevice[{fieldName.field, part}] = dstDevice;
        }
        return copyIdx;
    };

    for (uint32_t stage = 0; stage < stages.size(); ++stage) {
        const auto& spec = stages[stage];
        if (!spec.access && !spec.publishReads.empty()) {
            Instruction pub{.kind = InstructionKind::Publish, .stage = stage, .part = 0, .barrier = false};
            std::optional<uint32_t> commonDevice;
            bool mixedDevices = false;
            for (const auto& read : spec.publishReads) {
                for (const uint32_t part : activeParts) {
                    const FieldPartKey key{read.field, part};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    const uint32_t dev = (origProducer == Input::StepStart) ? startSourceDevice(key) : domainOf(key);
                    if (!commonDevice)
                        commonDevice = dev;
                    else if (*commonDevice != dev)
                        mixedDevices = true;
                    pub.inputs.push_back({read, part, origProducer});
                    if (origProducer != Input::StepStart) pub.after.push_back(origProducer);
                }
            }
            if (fence) pub.after.push_back(*fence);
            normalizeAfter(pub.after);
            pub.device = mixedDevices ? Instruction::AnyDevice : commonDevice.value_or(spec.barrierDevice);
            const auto pubIdx = uint32_t(program.instructions.size());
            since.push_back(pubIdx);
            program.instructions.push_back(std::move(pub));
            continue;
        }
        if (!spec.access) {
            for (const auto& read : spec.barrierReads) {
                for (const uint32_t part : activeParts) {
                    const FieldPartKey key{read.field, part};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    if (origProducer == Input::StepStart && isResidentAtStart(key, spec.barrierDevice)) continue;
                    const uint32_t srcDevice =
                        (origProducer == Input::StepStart) ? startSourceDevice(key) : domainOf(key);
                    (void)ensureCopy(stage, read, part, origProducer, srcDevice, spec.barrierDevice, true);
                }
            }
            Instruction barrier{.kind = InstructionKind::Barrier,
                                .stage = stage,
                                .part = 0,
                                .barrier = true,
                                .device = spec.barrierDevice,
                                .after = since};
            if (since.empty() && fence) barrier.after.push_back(*fence);
            normalizeAfter(barrier.after);
            fence = uint32_t(program.instructions.size());
            since.clear();
            program.instructions.push_back(std::move(barrier));
            continue;
        }

        const auto& access = *spec.access;
        const auto partDevice = [&](uint32_t part) -> uint32_t {
            return part < spec.partDevices.size() ? spec.partDevices[part] : 0u;
        };

        // Pass 1: resolve inputs and emit deduplicated Copy instructions before stage runs.
        std::map<uint32_t, std::vector<Input>> resolvedInputs;
        for (const uint32_t part : activeParts) {
            const uint32_t dstDevice = partDevice(part);
            auto& inputs = resolvedInputs[part];
            for (const auto& read : access.reads) {
                const bool own = read.stepStart || access.reach == Reach::Rows ||
                                 std::ranges::find(access.writes, read.field,
                                                   [](const Name& name) { return name.field; }) != access.writes.end();
                if (own) {
                    const FieldPartKey key{read.field, part};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    uint32_t actualProducer = origProducer;
                    if (origProducer == Input::StepStart) {
                        if (!isResidentAtStart(key, dstDevice))
                            actualProducer =
                                ensureCopy(stage, read, part, origProducer, startSourceDevice(key), dstDevice, false);
                    } else {
                        actualProducer = ensureCopy(stage, read, part, origProducer, domainOf(key), dstDevice, false);
                    }
                    inputs.push_back({read, part, actualProducer});
                    continue;
                }
                for (const uint32_t from : activeParts) {
                    const FieldPartKey key{read.field, from};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    uint32_t actualProducer = origProducer;
                    if (origProducer == Input::StepStart) {
                        if (!isResidentAtStart(key, dstDevice))
                            actualProducer =
                                ensureCopy(stage, read, from, origProducer, startSourceDevice(key), dstDevice, false);
                    } else {
                        actualProducer = ensureCopy(stage, read, from, origProducer, domainOf(key), dstDevice, false);
                    }
                    inputs.push_back({read, from, actualProducer});
                }
            }
        }

        // Pass 2: group parts stably by device so consecutive GPU parts can batch cleanly.
        std::vector<uint32_t> order = activeParts;
        std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return partDevice(a) < partDevice(b); });

        struct Emitted {
            uint32_t part;
            uint32_t index;
            uint32_t device;
        };
        std::vector<Emitted> emitted;
        emitted.reserve(order.size());
        for (const uint32_t part : order) {
            const uint32_t dev = partDevice(part);
            Instruction instruction{.kind = InstructionKind::Run,
                                    .stage = stage,
                                    .part = part,
                                    .barrier = false,
                                    .device = dev,
                                    .inputs = std::move(resolvedInputs[part]),
                                    .outputs = access.writes};
            for (const auto& input : instruction.inputs)
                if (input.producer != Input::StepStart) instruction.after.push_back(input.producer);
            if (fence) instruction.after.push_back(*fence);
            normalizeAfter(instruction.after);
            const auto index = uint32_t(program.instructions.size());
            since.push_back(index);
            emitted.push_back({part, index, dev});
            program.instructions.push_back(std::move(instruction));
        }

        // Pass 3: update latest writer/domain after all parts of the stage are emitted.
        for (const auto& item : emitted) {
            for (const auto& write : access.writes) {
                const FieldPartKey key{write.field, item.part};
                written[key] = item.index;
                writtenDevice[key] = item.device;
            }
        }
    }
    return program;
}

Program build(std::span<const StageBuildSpec> stages, size_t parts, const DomainMap& initialDomains) {
    BuildContext context;
    for (const auto& [key, dev] : initialDomains) context.resident[key] = {dev};
    return build(stages, parts, context);
}

Program build(std::span<const std::optional<StageAccess>> stages, size_t parts) {
    std::vector<StageBuildSpec> specs;
    specs.reserve(stages.size());
    for (const auto& stage : stages) specs.push_back({.access = stage});
    return build(specs, parts, BuildContext{});
}

}
