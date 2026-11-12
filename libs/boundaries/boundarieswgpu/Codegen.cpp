#include "Codegen.hpp"

#include <format>

#include <lattice-tools/Exception.hpp>

namespace Boundaries::Wgpu {

namespace {

using Error = Lattice::Exception<Program>;

/// WGSL of a primitive's distance in local coordinates `l` with parameters `q`.
std::string primitive(Op op, const std::string& l, const std::string& q) {
    switch (op) {
    case Op::Sphere: return std::format("length({}) - {}[0].x", l, q);
    case Op::Box: return std::format("sdBox({}, {}).w", l, q);
    case Op::Capsule: return std::format("sdCapsule({}, {}).w", l, q);
    case Op::Cylinder: return std::format("sdCylinder({}, {}).w", l, q);
    case Op::HalfSpace: return std::format("sdHalfSpace({}, {}).w", l, q);
    case Op::InfiniteCylinder: return std::format("sdInfiniteCylinder({}, {}).w", l, q);
    default: throw Error("operation {} is not a primitive", uint32_t(op));
    }
}

}

std::string generateDistance(const Program& program, std::string_view name) {
    if (program.code.empty()) throw Error("geometry program is empty");
    std::string out = std::format("fn {}(p: vec3<f32>) -> f32 {{\n    let h = vec4<f32>(p, 1.0);\n", name);
    std::vector<std::string> stack;
    for (size_t i = 0; i < program.code.size(); ++i) {
        const Op op = program.code[i].op;
        const std::string value = std::format("d{}", i);
        const std::string instruction = std::format("geometryCode[{}u]", i);
        if (isPrimitive(op)) {
            out += std::format("    let i{0} = {1};\n    let {2} = i{0}.scale * ({3});\n", i, instruction, value,
                               primitive(op, std::format("geometryLocal(i{}, h)", i), std::format("i{}.params", i)));
        } else if (isBinary(op)) {
            if (stack.size() < 2) throw Error("instruction {} needs two operands", i);
            const std::string b = stack.back();
            stack.pop_back();
            const std::string a = stack.back();
            stack.pop_back();
            std::string expression;
            switch (op) {
            case Op::Union: expression = std::format("min({}, {})", a, b); break;
            case Op::Intersect: expression = std::format("max({}, {})", a, b); break;
            case Op::Subtract: expression = std::format("max({}, -{})", a, b); break;
            default: expression = std::format("geometrySmoothUnion({}, {}, {}.params[0].x)", a, b, instruction); break;
            }
            out += std::format("    let {} = {};\n", value, expression);
        } else {
            if (stack.empty()) throw Error("instruction {} needs an operand", i);
            const std::string a = stack.back();
            stack.pop_back();
            const std::string expression = op == Op::Round ? std::format("{} - {}.params[0].x", a, instruction)
                                                           : std::format("abs({}) - {}.params[0].x", a, instruction);
            out += std::format("    let {} = {};\n", value, expression);
        }
        stack.push_back(value);
    }
    if (stack.size() != 1) throw Error("geometry program leaves {} values instead of one", stack.size());
    out += std::format("    return -{};\n}}\n", stack.back());
    return out;
}

std::string generateFace(const Program& program, std::string_view name) {
    if (program.code.empty()) throw Error("geometry program is empty");
    std::string out = std::format("fn {}(p: vec3<f32>) -> u32 {{\n    let h = vec4<f32>(p, 1.0);\n", name);
    std::vector<size_t> stack;
    for (size_t i = 0; i < program.code.size(); ++i) {
        const Op op = program.code[i].op;
        const std::string instruction = std::format("geometryCode[{}u]", i);
        if (isPrimitive(op)) {
            const std::string l = std::format("l{}", i), q = std::format("i{}.params", i);
            const std::string part = op == Op::Box         ? std::format("partBox({}, {})", l, q)
                                     : op == Op::Cylinder  ? std::format("partCylinder({}, {})", l, q)
                                     : op == Op::Capsule   ? std::format("partCapsule({}, {})", l, q)
                                     : op == Op::HalfSpace ? std::string("0u")
                                                           : std::format("partHalf({}.x)", l);
            out += std::format("    let i{0} = {1};\n    let l{0} = geometryLocal(i{0}, h);\n"
                               "    let d{0} = i{0}.scale * ({2});\n    let f{0} = geometryFace({0}u, {3});\n",
                               i, instruction, primitive(op, l, q), part);
        } else if (isBinary(op)) {
            if (stack.size() < 2) throw Error("instruction {} needs two operands", i);
            const size_t b = stack.back();
            stack.pop_back();
            const size_t a = stack.back();
            stack.pop_back();
            if (op == Op::SmoothUnion) {
                out += std::format(
                    "    let k{0} = {1}.params[0].x;\n    let d{0} = geometrySmoothUnion(d{2}, d{3}, k{0});\n"
                    "    let f{0} = select(select(f{2}, f{3}, d{3} < d{2}), geometryFace({0}u, 0u), "
                    "abs(d{2} - d{3}) < k{0});\n",
                    i, instruction, a, b);
            } else {
                const std::string second = op == Op::Union       ? std::format("d{} < d{}", b, a)
                                           : op == Op::Intersect ? std::format("d{} > d{}", b, a)
                                                                 : std::format("-d{} > d{}", b, a);
                const std::string value = op == Op::Subtract ? std::format("-d{}", b) : std::format("d{}", b);
                out += std::format("    let c{0} = {1};\n    let d{0} = select(d{2}, {3}, c{0});\n"
                                   "    let f{0} = select(f{2}, f{4}, c{0});\n",
                                   i, second, a, value, b);
            }
        } else {
            if (stack.empty()) throw Error("instruction {} needs an operand", i);
            const size_t a = stack.back();
            stack.pop_back();
            if (op == Op::Round)
                out += std::format("    let d{0} = d{1} - {2}.params[0].x;\n    let f{0} = f{1};\n", i, a, instruction);
            else
                out += std::format("    let d{0} = abs(d{1}) - {2}.params[0].x;\n"
                                   "    let f{0} = f{1} ^ select(0u, GEOMETRY_FACE_SIDE, d{1} < 0.0);\n",
                                   i, a, instruction);
        }
        stack.push_back(i);
    }
    if (stack.size() != 1) throw Error("geometry program leaves {} values instead of one", stack.size());
    out += std::format("    return f{};\n}}\n", stack.back());
    return out;
}

std::string interpretedDistance(const Program&, std::string_view name) {
    return std::format("fn {}(p: vec3<f32>) -> f32 {{ return geometryDistance(p); }}\n", name);
}

std::vector<Op> structure(const Program& program) {
    std::vector<Op> ops;
    ops.reserve(program.code.size());
    for (const Instruction& instruction : program.code) ops.push_back(instruction.op);
    return ops;
}

}
