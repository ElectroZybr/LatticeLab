#pragma once

#include <algorithm>
#include <span>
#include <string_view>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>

namespace Parallel {

/// Колонки, которые стадия читает и пишет, — по именам.
struct StageAccess {
    std::vector<std::string_view> reads, writes;

    /// Одна пишет то, что другая читает или пишет: их порядок важен, вместе их не запустить.
    bool conflicts(const StageAccess& other) const {
        const auto touches = [](const std::vector<std::string_view>& columns, std::string_view column) {
            return std::ranges::find(columns, column) != columns.end();
        };
        for (const auto column : writes)
            if (touches(other.reads, column) || touches(other.writes, column)) return true;
        for (const auto column : other.writes)
            if (touches(reads, column)) return true;
        return false;
    }
};

/// Имена колонок по тегам: `Tag::name`.
template<class... Tags>
std::vector<std::string_view> columns() {
    return {Tags::name...};
}

/// Стадия конвейера, которая объявляет свой доступ: по нему исполнитель строит зависимости.
struct StageAPI : Lattice::PipelineAPI { virtual StageAccess access() const = 0; };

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
