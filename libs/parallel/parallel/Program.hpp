#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <typeindex>
#include <utility>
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

enum class InstructionKind : uint8_t { Run, Copy, Publish, Barrier };

/// Задача шага: стадия над одной частью, перенос версии между устройствами, публикация или барьер.
struct Instruction {
    static constexpr uint32_t AnyDevice = UINT32_MAX;

    InstructionKind kind = InstructionKind::Run;
    uint32_t stage = 0, part = 0;
    /// Непрозрачная стадия: ждёт все инструкции до себя, все после ждут её; part — 0.
    bool barrier = false;
    /// Индекс устройства исполнения (или домена назначения для Copy): 0 = cpu0, 1 = gpu0, ...
    /// Для Publish может быть AnyDevice, если части поля лежат на разных устройствах.
    uint32_t device = 0;
    /// Для Copy: устройство-источник, копируемое поле, исходный производитель (или StepStart),
    /// и флаг публикации копии обратно в таблицу (для Barrier-читателей на host).
    uint32_t fromDevice = 0;
    std::optional<Name> copyField;
    uint32_t copyProducer = Input::StepStart;
    bool publishCopy = false;
    std::vector<Input> inputs;
    std::vector<Name> outputs;
    /// Инструкции, от которых эта инструкция зависит, по возрастанию без повторов.
    std::vector<uint32_t> after;
};

/// Шаблон шага: инструкции в порядке выдачи. Строится один раз и повторяется каждый шаг.
struct Program {
    std::vector<Instruction> instructions;
    size_t parts = 0;
};

/// Описание стадии для построения гетерогенной программы шага с размещением по устройствам.
struct StageBuildSpec {
    std::string name;
    std::optional<StageAccess> access; // std::nullopt => Publish (если задан publishReads) или Barrier
    /// Для Barrier: поля, которые непрозрачная стадия требует в памяти barrierDevice.
    std::vector<Name> barrierReads;
    /// Для Publish: поля, читаемые напрямую в их текущем домене (без Copy и без глобального барьера).
    std::vector<Name> publishReads;
    /// Индекс устройства для каждой части (пусто => 0 для всех частей).
    std::vector<uint32_t> partDevices;
    uint32_t barrierDevice = 0;
};

using FieldPartKey = std::pair<std::type_index, uint32_t>;
using DomainMap = std::map<FieldPartKey, uint32_t>;
using ResidentDomains = std::map<FieldPartKey, std::vector<uint32_t>>;

struct BuildContext {
    /// Домены, где уже есть версия начала шага; первый индекс — владелец версии.
    ResidentDomains resident;
    /// Части, включаемые в программу (пусто => все [0, parts)).
    std::vector<uint32_t> activeParts;

    bool operator==(const BuildContext&) const = default;
};

/// Стадии в порядке шага над `parts` частями — по инструкции на часть. Поле, которое стадия
/// пишет, она читает в своей части; только читаемое — во всех частях своего охвата (`All`,
/// пока и `Neighbors`), `StepStart` — в своей. Стадия без доступа (nullopt) — барьер.
Program build(std::span<const std::optional<StageAccess>> stages, size_t parts);

/// Гетерогенная версия build: размещает части стадий по устройствам и автоматически вставляет
/// дедуплицированные Copy-инструкции при переходе версий между доменами памяти.
Program build(std::span<const StageBuildSpec> stages, size_t parts, const DomainMap& initialDomains);

/// Расширенная версия build с множеством резидентных доменов на старт шага, активными частями и Publish.
Program build(std::span<const StageBuildSpec> stages, size_t parts, const BuildContext& context = {});

}
