#include "GeometrySource.hpp"

#include <filesystem>

#include <boundaries/Program.hpp>
#include <wgpu/ShaderFile.hpp>

#include "GpuGeometry.hpp"

namespace Boundaries::Wgpu {

namespace {

using Op = Boundaries::Op;

void requireOp(const std::string& text, std::string_view name, Op op) {
    ::Wgpu::requireShaderConstant(text, name, int64_t(op), "geometry");
}

// The machine relies on the order primitives < binary < unary.
static_assert(Op::InfiniteCylinder < Op::Union && Op::SmoothUnion < Op::Round && Op::Round < Op::Shell);

}

std::string moduleShader(std::string_view file) {
    return ::Wgpu::readShader(std::filesystem::path(BOUNDARIES_SHADERS) / file);
}

// The machine mirrors the C++ code: a mismatch fails when the shader is requested, not in a simulation.
std::string geometrySource() {
    auto text = moduleShader("Geometry.wgsl");
    ::Wgpu::requireShaderConstant(text, "GEOMETRY_DEPTH", MaxDepth, "geometry");
    requireOp(text, "OP_SPHERE", Op::Sphere);
    requireOp(text, "OP_BOX", Op::Box);
    requireOp(text, "OP_CAPSULE", Op::Capsule);
    requireOp(text, "OP_CYLINDER", Op::Cylinder);
    requireOp(text, "OP_HALF_SPACE", Op::HalfSpace);
    requireOp(text, "OP_INFINITE_CYLINDER", Op::InfiniteCylinder);
    requireOp(text, "OP_UNION", Op::Union);
    requireOp(text, "OP_INTERSECT", Op::Intersect);
    requireOp(text, "OP_SUBTRACT", Op::Subtract);
    requireOp(text, "OP_SMOOTH_UNION", Op::SmoothUnion);
    requireOp(text, "OP_ROUND", Op::Round);
    requireOp(text, "OP_SHELL", Op::Shell);
    ::Wgpu::requireShaderConstant(text, "GEOMETRY_FACE_SHIFT", FaceShift, "geometry");
    ::Wgpu::requireShaderConstant(text, "GEOMETRY_FACE_HALF", FaceHalf, "geometry");
    ::Wgpu::requireShaderConstant(text, "GEOMETRY_FACE_SIDE", FaceSide, "geometry");
    return text;
}

}
