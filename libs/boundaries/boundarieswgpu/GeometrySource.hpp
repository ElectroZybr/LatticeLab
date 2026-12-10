#pragma once

#include <string>
#include <string_view>

#include <geometrywgpu/GeometrySource.hpp>

namespace Boundaries::Wgpu {

using ::Geometry::Wgpu::geometrySource;

/// Text of a shader file of this module (`shaders/` in the module root).
std::string moduleShader(std::string_view file);

}
