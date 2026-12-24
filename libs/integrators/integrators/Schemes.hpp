#pragma once

#include <compute/Function.hpp>
#include <data/Uniform.hpp>
#include <particledynamics/IntegratorAPI.hpp>

#include "Signature.hpp"

namespace Integrators {

/// Интегратор Velocity Verlet вокруг произвольного тела взаимодействий (чистая модель без бэкендов).
class Verlet final : public ParticleDynamics::IntegratorAPI {
public:
    explicit Verlet(float dt = 0.002f) : stepDt(dt), params_(StepParams{.dt = dt}) {}
    ~Verlet() override { params_.buffer().close(); }
    Verlet(const Verlet&) = delete;
    Verlet& operator=(const Verlet&) = delete;

    float stepDt = 0.002f;
    float dt() const noexcept override { return params_.snapshot().dt; }
    void setDt(float dt) noexcept {
        stepDt = dt;
        params_.set({.dt = dt});
    }
    Data::Uniform<StepParams>& params() noexcept { return params_; }

    static Compute::Function function(const Compute::Function& interactions) {
        Compute::Function step;
        step.add(Compute::fn<VerletPredict>("predict"));
        step.add(interactions);
        step.add(Compute::fn<VerletCorrect>("correct"));
        return step;
    }

    Compute::Function buildStep(const Compute::Function& interactions) override {
        auto step = function(interactions);
        step.bind(params_);
        return step;
    }

private:
    Data::Uniform<StepParams> params_;
};

/// Интегратор Leapfrog KDK вокруг произвольного тела взаимодействий (чистая модель без бэкендов).
class Kdk final : public ParticleDynamics::IntegratorAPI {
public:
    explicit Kdk(float dt = 0.002f) : stepDt(dt), params_(StepParams{.dt = dt}) {}
    ~Kdk() override { params_.buffer().close(); }
    Kdk(const Kdk&) = delete;
    Kdk& operator=(const Kdk&) = delete;

    float stepDt = 0.002f;
    float dt() const noexcept override { return params_.snapshot().dt; }
    void setDt(float dt) noexcept {
        stepDt = dt;
        params_.set({.dt = dt});
    }
    Data::Uniform<StepParams>& params() noexcept { return params_; }

    static Compute::Function function(const Compute::Function& interactions) {
        Compute::Function step;
        step.add(Compute::fn<KdkKickDrift>("drift"));
        step.add(interactions);
        step.add(Compute::fn<KdkKick>("kick"));
        return step;
    }

    Compute::Function buildStep(const Compute::Function& interactions) override {
        auto step = function(interactions);
        step.bind(params_);
        return step;
    }

private:
    Data::Uniform<StepParams> params_;
};

} // namespace Integrators
