#pragma once

#include <string>
#include <string_view>

namespace Boundaries::Wgpu {

/// WGSL of the geometry machine (Geometry.wgsl), for shaders outside this module that
/// evaluate a program (drawing the geometry). Prepend it to a shader that declares
///     @group(G) @binding(B) var<storage, read> geometryCode: array<Instruction>;
/// and calls sampleGeometry / geometryDistance.
/// The text is read from the file and checked against the C++ operation codes on each call.
std::string geometrySource();

/// Text of a shader file of this module (`shaders/` in the module root).
std::string moduleShader(std::string_view file);

}
