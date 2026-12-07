#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include <lattice-tools/Param.hpp>
#include <lattice-tools/Value.hpp>

namespace EditorSettings {

inline double number(const Lattice::Value& value) {
    return value.is<int64_t>() ? static_cast<double>(value.get<int64_t>()) : value.get<double>();
}

struct Profile {
    std::string target;
    double step = 0;
    std::string scale = "linear";
    double sensitivity = 0;
    Lattice::Array bounds;
    std::string unit;

    Lattice::ParamResult setBounds(const Lattice::Array& next) {
        if (!next.empty() && (next.size() != 2 || !finiteNumber(next[0]) || !finiteNumber(next[1]) ||
                              number(next[0]) >= number(next[1])))
            return Lattice::reject(Lattice::ParamError::Range,
                                   "bounds must be empty or an increasing pair of finite numbers");
        bounds = next;
        return {};
    }

    Lattice::Object resolve(bool integer, const Lattice::ParamRules& rules) const {
        auto min = rules.min;
        auto max = rules.max;
        if (!bounds.empty()) {
            double low = std::max(min.value_or(-std::numeric_limits<double>::max()), number(bounds[0]));
            double high = std::min(max.value_or(std::numeric_limits<double>::max()), number(bounds[1]));
            if (integer) {
                low = std::ceil(low);
                high = std::floor(high);
            }
            if (low < high) {
                min = low;
                max = high;
            }
        }
        const bool track = min && max && *min < *max;
        const bool logarithmic = scale == "log" && track && *min > 0;
        const double automatic = track && !logarithmic ? *max / 1000 - *min / 1000 : 0;
        const double increment = step > 0 ? step : automatic;
        Lattice::Object result{{"step", integer ? std::max(1.0, std::round(step)) : increment},
                               {"sensitivity", sensitivity > 0 ? sensitivity : (integer ? 1 : 0.01)},
                               {"relativeSensitivity", !integer && sensitivity == 0},
                               {"scale", logarithmic ? "log" : "linear"}};
        if (min) result.emplace("min", *min);
        if (max) result.emplace("max", *max);
        if (!unit.empty()) result.emplace("unit", unit);
        return result;
    }

private:
    static bool finiteNumber(const Lattice::Value& value) {
        return (value.is<double>() || value.is<int64_t>()) && std::isfinite(number(value));
    }
};

}
