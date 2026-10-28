#pragma once

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

/// How a surface answers light: its color and opacity, the light it emits and the
/// parameters of the lighting model (Blinn–Phong: x — specular, y — shininess). One record
/// for every renderer; WGSL mirrors it as `Material` (shaders/lighting/*.wgsl).
struct Material {
    glm::vec3 color{0.7f, 0.72f, 0.75f};
    float opacity = 1.0f;
    glm::vec3 emission{0.0f};
    float pad = 0.0f;
    glm::vec4 params{0.3f, 32.0f, 0.0f, 0.0f};
};

static_assert(sizeof(Material) == 48);
