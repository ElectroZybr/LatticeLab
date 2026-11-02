#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "Stage.hpp"

namespace Parallel {

/// Версия поля части, которую читает инструкция.
struct Input {
    static constexpr uint32_t StepStart = UINT32_MAX;
    Name name; // как поле зовёт стадия: тег в PartIo
    uint32_t part;
    /// Инструкция этого шага, которая записала версию; StepStart — версия, с которой шаг начался.
    uint32_t producer;
};

/// Задача шага: стадия над одной частью.
struct Instruction {
    uint32_t stage, part;
    std::vector<Input> inputs;
    std::vector<Name> outputs;
    /// Инструкции, чьи выходы она читает, по возрастанию.
    std::vector<uint32_t> after;
};

/// Шаблон шага: инструкции в порядке выдачи. Строится один раз и повторяется каждый шаг.
struct Program {
    std::vector<Instruction> instructions;
    size_t parts = 0;
};

/// Стадии в порядке шага над `parts` частями — по инструкции на часть. Поле, которое стадия
/// пишет, она читает в своей части; только читаемое — во всех частях своего охвата (`All`,
/// пока и `Neighbors`), `StepStart` — в своей.
Program build(std::span<const StageAccess> stages, size_t parts);

}
