#include "Executor.hpp"

#include <lattice-tools/Exception.hpp>

namespace Parallel::Cpu {

using Error = Lattice::Exception<Executor>;

void Executor::setStages(std::vector<Stage> stages) {
    for (const auto& stage : stages)
        if (!stage.opaque && (!stage.model || !stage.kernel)) throw Error("a stage without a model or a CPU kernel");
    std::lock_guard lock(mutex_);
    stages_ = std::move(stages);
    stale_ = true;
}

Transfer::ReadLease Executor::latest(std::type_index field, uint32_t part) {
    auto& versions = table_.field(field, part);
    const auto version = versions.source().latest();
    if (!version) throw Error("field '{}' of part {} has no version yet", field.name(), part);
    const auto delivery = versions.read(*version, memory_);
    // На одной дорожке копий нет: версия уже в памяти исполнителя.
    if (delivery.completion().status() != Transfer::Completion::Status::Ready)
        throw Error("field '{}' of part {} is not in the executor's memory", field.name(), part);
    return delivery.read();
}

void Executor::run() {
    std::lock_guard lock(mutex_);
    if (stale_) {
        std::vector<std::optional<StageAccess>> access;
        for (const auto& stage : stages_)
            access.push_back(stage.opaque ? std::nullopt : std::optional{stage.model->access()});
        program_ = build(access, table_.count());
        stale_ = false;
    }
    std::vector<std::pair<Name, Transfer::ReadLease>> start;
    for (const auto& instruction : program_.instructions)
        for (const auto& input : instruction.inputs)
            if (input.name.stepStart) start.emplace_back(input.name, latest(input.name.field, input.part));
    std::vector<bool> prepared(stages_.size());
    std::vector<Transfer::ReadLease> reads;
    std::vector<Transfer::WriteLease> writes;
    size_t held = 0;
    for (const auto& instruction : program_.instructions) {
        const auto& stage = stages_[instruction.stage];
        if (instruction.barrier) {
            stage.opaque->run();
            continue;
        }
        if (!prepared[instruction.stage]) {
            stage.model->prepare();
            prepared[instruction.stage] = true;
        }
        PartIo io{instruction.part, table_.rows(instruction.part)};
        reads.clear();
        reads.reserve(instruction.inputs.size());
        for (const auto& input : instruction.inputs) {
            const auto& lease =
                input.name.stepStart ? start[held++].second : reads.emplace_back(latest(input.name.field, input.part));
            io.input(input.name.tag, input.part, lease, table_.rows(input.part));
        }
        writes.clear();
        writes.reserve(instruction.outputs.size());
        for (const auto& output : instruction.outputs) {
            auto write = table_.field(output.field, instruction.part).write(memory_);
            if (!write) throw Error("no free buffer for field '{}' of part {}", output.text, instruction.part);
            io.output(output.tag, writes.emplace_back(std::move(*write)));
        }
        Cpu::run(team_, *stage.kernel, io);
        for (size_t i = 0; i < writes.size(); ++i)
            table_.field(instruction.outputs[i].field, instruction.part).publish(std::move(writes[i]));
    }
}

}
