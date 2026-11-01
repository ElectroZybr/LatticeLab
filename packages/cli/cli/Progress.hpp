#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <async/Progress.hpp>
#include <lattice-tools/Value.hpp>
#include <lattice-tools/TextFormatter.hpp>

namespace Console {

/// An action's result `{phase, done, total, unit}`: how far work has gone.
struct Progress {
    uint64_t done = 0;
    uint64_t total = 0;
    std::string unit;

    static std::optional<Progress> from(const Lattice::Value& value) {
        if (!value.is<Lattice::ObjectPtr>()) return std::nullopt;
        const auto object = value.get<Lattice::Object>();
        const auto field = [&](const char* name) { return object.find(name); };
        if (field("done") == object.end() || field("total") == object.end()) return std::nullopt;
        Progress result{.done = uint64_t(field("done")->second.get<int64_t>()),
                        .total = uint64_t(field("total")->second.get<int64_t>())};
        if (const auto unit = field("unit"); unit != object.end()) result.unit = unit->second.toString();
        return result;
    }

    static Progress from(const Async::Progress& progress) {
        return {.done = progress.done, .total = progress.total, .unit = std::string(progress.unit)};
    }

    bool finished() const noexcept { return !total || done >= total; }
    std::string line(const Lattice::TextTheme& theme, double rate = 0.0) const;
};
}
