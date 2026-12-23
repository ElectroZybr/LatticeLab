#pragma once

#include <compute/ComputeAPI.hpp>
#include <data/Uniform.hpp>

#include "LennardJones.hpp"
#include "Signature.hpp"

namespace ForceFields {

/// Узел-источник парного взаимодействия Леннарда-Джонса (чистая модель без бэкендов).
class LennardJonesForce final : public Compute::FlowSourceAPI {
public:
    explicit LennardJonesForce(LennardJones initial = {.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f})
        : epsilon(initial.epsilon), sigma(initial.sigma), cutoff(initial.cutoff), params_(initial) {}
    ~LennardJonesForce() override { params_.buffer().close(); }
    LennardJonesForce(const LennardJonesForce&) = delete;
    LennardJonesForce& operator=(const LennardJonesForce&) = delete;

    float epsilon = 1.0f;
    float sigma = 0.2f;
    float cutoff = 0.5f;

    void setEpsilon(float v) noexcept {
        epsilon = v;
        params_.update([v](LennardJones& p) { p.epsilon = v; });
    }
    void setSigma(float v) noexcept {
        sigma = v;
        params_.update([v](LennardJones& p) { p.sigma = v; });
    }
    void setCutoff(float v) noexcept {
        cutoff = v;
        params_.update([v](LennardJones& p) { p.cutoff = v; });
    }
    Data::Uniform<LennardJones>& params() noexcept { return params_; }

    Compute::Flow flow() override {
        Compute::Flow f("lj");
        f.add(Compute::fn<Pairs>("lj"));
        f.bind(params_);
        return f;
    }

private:
    Data::Uniform<LennardJones> params_;
};

} // namespace ForceFields
