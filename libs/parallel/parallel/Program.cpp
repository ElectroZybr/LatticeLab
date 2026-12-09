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

Program build(std::span<const StageBuildSpec> stages, size_t parts, const DomainMap& initialDomains) {
    Program program{.parts = parts};
    std::map<FieldPartKey, uint32_t> written;
    std::map<FieldPartKey, uint32_t> writtenDevice;
    using CopyKey = std::tuple<std::type_index, uint32_t, uint32_t, uint32_t>;
    std::map<CopyKey, uint32_t> copies;
    std::optional<uint32_t> fence;
    std::vector<uint32_t> since; // инструкции после последнего барьера

    const auto domainOf = [&](const FieldPartKey& key) -> uint32_t {
        if (const auto it = writtenDevice.find(key); it != writtenDevice.end()) return it->second;
        if (const auto it = initialDomains.find(key); it != initialDomains.end()) return it->second;
        return 0;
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
        if (!spec.access) {
            for (const auto& read : spec.barrierReads) {
                for (uint32_t part = 0; part < parts; ++part) {
                    const FieldPartKey key{read.field, part};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    const uint32_t srcDevice = (origProducer == Input::StepStart)
                                                   ? (initialDomains.contains(key) ? initialDomains.at(key) : 0u)
                                                   : domainOf(key);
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
        std::vector<std::vector<Input>> resolvedInputs(parts);
        for (uint32_t part = 0; part < parts; ++part) {
            const uint32_t dstDevice = partDevice(part);
            for (const auto& read : access.reads) {
                const bool own = read.stepStart || access.reach == Reach::Rows ||
                                 std::ranges::find(access.writes, read.field,
                                                   [](const Name& name) { return name.field; }) != access.writes.end();
                for (uint32_t from = own ? part : 0; from < (own ? part + 1 : parts); ++from) {
                    const FieldPartKey key{read.field, from};
                    const auto producerIt = written.find(key);
                    const uint32_t origProducer =
                        (read.stepStart || producerIt == written.end()) ? Input::StepStart : producerIt->second;
                    const uint32_t srcDevice = (origProducer == Input::StepStart)
                                                   ? (initialDomains.contains(key) ? initialDomains.at(key) : 0u)
                                                   : domainOf(key);
                    const uint32_t actualProducer =
                        ensureCopy(stage, read, from, origProducer, srcDevice, dstDevice, false);
                    resolvedInputs[part].push_back({read, from, actualProducer});
                }
            }
        }

        // Pass 2: group parts stably by device so consecutive GPU parts can batch cleanly.
        std::vector<uint32_t> order(parts);
        for (uint32_t part = 0; part < parts; ++part) order[part] = part;
        std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) { return partDevice(a) < partDevice(b); });

        struct Emitted {
            uint32_t part;
            uint32_t index;
            uint32_t device;
        };
        std::vector<Emitted> emitted;
        emitted.reserve(parts);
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

Program build(std::span<const std::optional<StageAccess>> stages, size_t parts) {
    std::vector<StageBuildSpec> specs;
    specs.reserve(stages.size());
    for (const auto& stage : stages) specs.push_back({.access = stage});
    return build(specs, parts, {});
}

}
