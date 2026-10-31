#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace Wgpu {

/// Text of a WGSL file. Shaders are files next to the code that uses them (`shaders/` in the
/// module root); the module passes the path, the shader is read when its object is created.
/// A bundled module path beside the executable takes priority over the original source path.
std::string readShader(const std::filesystem::path& path);

/// Value of `const NAME: u32 = <n>u;` in WGSL text, or -1 when there is none.
int64_t shaderConstant(std::string_view text, std::string_view name);

/// Throws unless the shader's constant equals the C++ value it mirrors (operation codes,
/// record sizes), so a mismatch fails when the object is created, not in a simulation.
void requireShaderConstant(std::string_view text, std::string_view name, int64_t expected, std::string_view shader);

}
