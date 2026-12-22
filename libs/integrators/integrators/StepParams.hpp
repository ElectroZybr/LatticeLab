#pragma once

#include <data/Uniform.hpp>

namespace Integrators {

/// Параметры шага интегратора.
struct StepParams { float dt = 0.01f; };
static_assert(Data::WgslUniformCompatible<StepParams>);

} // namespace Integrators
