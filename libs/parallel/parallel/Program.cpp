#include "Program.hpp"

#include <algorithm>
#include <map>

namespace Parallel {

Program build(std::span<const std::optional<StageAccess>> stages, size_t parts) {
    Program program{.parts = parts};
    std::map<std::pair<std::type_index, uint32_t>, uint32_t> written;
    std::optional<uint32_t> fence;
    std::vector<uint32_t> since; // инструкции после последнего барьера
    for (uint32_t stage = 0; stage < stages.size(); ++stage) {
        if (!stages[stage]) {
            Instruction barrier{.stage = stage, .part = 0, .barrier = true, .after = since};
            if (since.empty() && fence) barrier.after.push_back(*fence);
            fence = uint32_t(program.instructions.size());
            since.clear();
            program.instructions.push_back(std::move(barrier));
            continue;
        }
        const auto& access = *stages[stage];
        for (uint32_t part = 0; part < parts; ++part) {
            Instruction instruction{.stage = stage, .part = part, .outputs = access.writes};
            for (const auto& read : access.reads) {
                const bool own = read.stepStart || access.reach == Reach::Rows ||
                                 std::ranges::find(access.writes, read.field,
                                                   [](const Name& name) { return name.field; }) != access.writes.end();
                for (uint32_t from = own ? part : 0; from < (own ? part + 1 : parts); ++from) {
                    const auto producer = written.find({read.field, from});
                    instruction.inputs.push_back(
                        {read, from,
                         read.stepStart || producer == written.end() ? Input::StepStart : producer->second});
                }
            }
            for (const auto& input : instruction.inputs)
                if (input.producer != Input::StepStart) instruction.after.push_back(input.producer);
            if (fence) instruction.after.push_back(*fence);
            std::ranges::sort(instruction.after);
            instruction.after.erase(std::ranges::unique(instruction.after).begin(), instruction.after.end());
            const auto index = uint32_t(program.instructions.size());
            for (const auto& write : access.writes) written[{write.field, part}] = index;
            since.push_back(index);
            program.instructions.push_back(std::move(instruction));
        }
    }
    return program;
}

}
