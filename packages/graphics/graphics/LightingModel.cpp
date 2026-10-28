#include "LightingModel.hpp"

#include <wgpu/ShaderFile.hpp>

BlinnPhong::BlinnPhong(const std::filesystem::path& shader)
    : source_(Wgpu::readShader(shader.empty() ? std::filesystem::path(GRAPHICS_SHADERS) / "lighting/BlinnPhong.wgsl"
                                              : shader)) {}
