#pragma once

#include <algorithm>
#include <span>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <lattice-tools/TypeName.hpp>

namespace Parallel {

/// Какие строки видит строка стадии: только себя, соседей в радиусе, все строки всех частей.
enum class Reach { Rows, Neighbors, All };

/// Версия поля, с которой начался шаг: стадия читает её, даже если поле уже переписали
/// стадии этого шага (прошлые силы Verlet). Только для полей с `Columns`.
template<class Tag>
struct StepStart {
    using Columns = typename Tag::Columns;
};

/// Колонка или поле по тегу: тип — для исполнителя, имя — для людей.
struct Name {
    std::type_index tag;
    std::string_view text;
    /// Поле, чью версию читают: у `StepStart<T>` — `T`, иначе сам тег.
    std::type_index field = tag;
    bool stepStart = false;

    bool operator==(const Name& other) const { return tag == other.tag; }
    bool operator==(std::string_view other) const { return text == other; }
};

/// Что стадия читает и пишет — колонки или поля по тегам — и какие строки видит.
struct StageAccess {
    std::vector<Name> reads, writes;
    Reach reach = Reach::Rows;
    float radius = 0.0f; // для Reach::Neighbors

    /// Одна пишет то, что другая читает или пишет: их порядок важен, вместе их не запустить.
    bool conflicts(const StageAccess& other) const {
        const auto touches = [](const std::vector<Name>& columns, const Name& column) {
            return std::ranges::find(columns, column) != columns.end();
        };
        for (const auto column : writes)
            if (touches(other.reads, column) || touches(other.writes, column)) return true;
        for (const auto column : other.writes)
            if (touches(reads, column)) return true;
        return false;
    }
};

/// Колонки по тегам: имя — `Tag::name`.
template<class... Tags>
std::vector<Name> columns() {
    return {Name{.tag = typeid(Tags), .text = Tags::name}...};
}

namespace detail {
template<class Tag>
struct FieldOf {
    using type = Tag;
    static constexpr bool stepStart = false;
};
template<class Tag>
struct FieldOf<StepStart<Tag>> {
    using type = Tag;
    static constexpr bool stepStart = true;
};
template<class Tag>
Name field() {
    using Of = FieldOf<Tag>;
    return {.tag = typeid(Tag),
            .text = Lattice::typeName<Tag>(),
            .field = typeid(typename Of::type),
            .stepStart = Of::stepStart};
}
}

/// Поля по тегам: поле — колонки, которые пишутся вместе (Data::Field).
template<class... Tags>
std::vector<Name> fields() {
    return {detail::field<Tags>()...};
}

/// Стадия конвейера, которая объявляет свой доступ: по нему исполнитель строит зависимости.
struct StageAPI : Lattice::PipelineAPI { virtual StageAccess access() const = 0; };

/// Узел, который видит программа шага, в порядке дерева: модель стадии или место тела.
struct Part { virtual ~Part() = default; };

/// Модель стадии: что читает и пишет. Ядра на устройствах — отдельные типы рядом с ней
/// (`Cpu::KernelAPI`, `Wgpu::KernelAPI`); исполнитель выбирает, где запустить.
struct StageModelAPI : Part {
    virtual StageAccess access() const = 0;
    /// Человекочитаемое имя стадии для таблицы размещения и программы (опционально).
    virtual std::string_view stageName() const { return {}; }
    /// Раз за шаг до ядер любой части, на одном потоке: ядра потом только читают модель.
    virtual void prepare() {}
};

/// Подпрограмма: стадии её поддерева в порядке дерева. Своей работы нет — её стадии встают
/// туда, где стоит `Body`.
struct Sequence {};

/// Место тела в программе: обёртка (схема интегратора) ставит его между своими стадиями и не знает,
/// что оборачивает; подпрограмму даёт Context.
struct Body final : Part {
    explicit Body(const Sequence& body) : body(body) {}
    const Sequence& body;
};

/// Волна каждой стадии в порядке конвейера: на одну позже последней более ранней стадии, с
/// которой она конфликтует. Стадии одной волны независимы и могут идти одновременно.
inline std::vector<size_t> waves(std::span<const StageAccess> stages) {
    std::vector<size_t> wave(stages.size(), 0);
    for (size_t i = 0; i < stages.size(); ++i)
        for (size_t j = 0; j < i; ++j)
            if (stages[i].conflicts(stages[j])) wave[i] = std::max(wave[i], wave[j] + 1);
    return wave;
}

}
