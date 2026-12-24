#pragma once

#include <compute/ComputeAPI.hpp>
#include <data/Uniform.hpp>

#include "LennardJones.hpp"
#include "Signature.hpp"

namespace ForceFields {

/// Узел-источник парного взаимодействия Леннарда-Джонса (чистая модель без бэкендов).
class LennardJonesForce final : public Compute::FunctionSourceAPI {
public:
    explicit LennardJonesForce(float initialCutoffRatio = 2.5f)
        : cutoffRatio(initialCutoffRatio), config_(LjConfig{.cutoffRatio = initialCutoffRatio}),
          mixTable_(1, {kMaxLjSpecies, kMaxLjSpecies}) {}
    ~LennardJonesForce() override {
        config_.buffer().close();
        mixTable_.close();
    }
    LennardJonesForce(const LennardJonesForce&) = delete;
    LennardJonesForce& operator=(const LennardJonesForce&) = delete;

    float cutoffRatio = 2.5f;

    void setCutoffRatio(float v) noexcept {
        cutoffRatio = v;
        config_.update([v](LjConfig& c) { c.cutoffRatio = v; });
    }
    Data::Uniform<LjConfig>& config() noexcept { return config_; }
    LjMixTable& mixTable() noexcept { return mixTable_; }

    Compute::Function function() override {
        Compute::Function f;
        f.whenChanged(Compute::fn<MixLj>("mix_lj"));
        f.add(Compute::fn<LennardJones>("lj"));
        f.bind(config_);
        f.bind(mixTable_);
        return f;
    }

private:
    Data::Uniform<LjConfig> config_;
    LjMixTable mixTable_;
};

} // namespace ForceFields
