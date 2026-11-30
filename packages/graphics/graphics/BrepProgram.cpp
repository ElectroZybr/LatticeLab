#include "BrepProgram.hpp"

#include <algorithm>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <lattice-tools/Exception.hpp>
#include "BrepPrimitives.hpp"

namespace Brep {
namespace {
using Error = Lattice::Exception<Boundaries::Program>;

template<class Operation>
TopoDS_Shape apply(const TopoDS_Shape& a, const TopoDS_Shape& b) {
    Operation operation{a, b};
    if (!operation.IsDone()) throw Error("Open CASCADE could not complete a geometry operation");
    operation.SimplifyResult(true, true);
    return operation.Shape();
}

TopoDS_Shape combine(Boundaries::Op op, const TopoDS_Shape& a, const TopoDS_Shape& b) {
    using enum Boundaries::Op;
    if (a.IsNull()) return op == Union ? b : a;
    if (b.IsNull()) return op == Intersect ? b : a;
    if (op == Union) return apply<BRepAlgoAPI_Fuse>(a, b);
    if (op == Intersect) return apply<BRepAlgoAPI_Common>(a, b);
    return apply<BRepAlgoAPI_Cut>(a, b);
}
}

Program::Program(const Boundaries::Program& program, const Boundaries::Space& space) : space_(space) {
    std::vector<int> stack;
    for (const auto& instruction : program.code) {
        Node node{instruction};
        if (!Boundaries::isPrimitive(instruction.op)) {
            const size_t count = Boundaries::isBinary(instruction.op) ? 2 : 1;
            if (stack.size() < count) throw Error("malformed geometry program");
            if (count == 2) {
                node.second = stack.back();
                stack.pop_back();
            }
            node.first = stack.back();
            stack.pop_back();
            node.analytic = nodes_[node.first].analytic && (node.second < 0 || nodes_[node.second].analytic) &&
                            instruction.op != Boundaries::Op::SmoothUnion;
        }
        stack.push_back(int(nodes_.size()));
        nodes_.push_back(node);
    }
    if (stack.size() != 1) throw Error("geometry program must leave one shape");
}

TopoDS_Shape Program::at(int index, double level) const {
    const Node& node = nodes_[index];
    const auto op = node.instruction.op;
    if (Boundaries::isPrimitive(op)) return primitive(node.instruction, level, space_);
    const double radius = node.instruction.params[0].x;
    if (op == Boundaries::Op::Round) return at(node.first, level + radius);
    if (op == Boundaries::Op::Shell) {
        if (radius + level <= 0) return {};
        return combine(Boundaries::Op::Subtract, at(node.first, radius + level), at(node.first, -radius - level));
    }
    if (op == Boundaries::Op::SmoothUnion) throw Error("a smooth union is an implicit surface");
    return combine(op, at(node.first, level), at(node.second, op == Boundaries::Op::Subtract ? -level : level));
}

std::optional<TopoDS_Shape> Program::solid() const {
    if (!nodes_.back().analytic) return {};
    return combine(Boundaries::Op::Intersect, at(int(nodes_.size()) - 1, 0), box(space_));
}

Boundaries::Program Program::expression(int index) const {
    const Node& node = nodes_[index];
    Boundaries::Program result;
    if (node.first >= 0) result = expression(node.first);
    if (node.second >= 0) {
        const auto second = expression(node.second);
        result.code.insert(result.code.end(), second.code.begin(), second.code.end());
    }
    result.code.push_back(node.instruction);
    uint32_t depth = 0;
    for (const auto& i : result.code) {
        if (Boundaries::isPrimitive(i.op))
            ++depth;
        else if (Boundaries::isBinary(i.op))
            --depth;
        result.depth = std::max(result.depth, depth);
    }
    return result;
}

void Program::section(int first, double firstLevel, int second, double secondLevel, bool tangent,
                      std::vector<CurveSource>& curves) const {
    if (nodes_[first].analytic && nodes_[second].analytic) {
        const auto a = at(first, firstLevel), b = at(second, secondLevel);
        if (!a.IsNull() && !b.IsNull()) curves.push_back({apply<BRepAlgoAPI_Section>(a, b), tangent});
    } else
        curves.push_back(
            {{}, tangent, ImplicitIntersection{expression(first), expression(second), firstLevel, secondLevel}});
}

void Program::curvesAt(int index, double level, std::vector<CurveSource>& curves) const {
    const Node& node = nodes_[index];
    const auto op = node.instruction.op;
    const double radius = node.instruction.params[0].x;
    if (node.analytic) {
        curves.push_back({at(index, level)});
        return;
    }
    if (op == Boundaries::Op::Round) {
        curvesAt(node.first, level + radius, curves);
        return;
    }
    if (op == Boundaries::Op::Shell) {
        curvesAt(node.first, radius + level, curves);
        curvesAt(node.first, -radius - level, curves);
        return;
    }
    curvesAt(node.first, level, curves);
    curvesAt(node.second, op == Boundaries::Op::Subtract ? -level : level, curves);
    if (op == Boundaries::Op::SmoothUnion) {
        section(node.first, level, node.second, level + radius, true, curves);
        section(node.second, level, node.first, level + radius, true, curves);
    } else
        section(node.first, level, node.second, op == Boundaries::Op::Subtract ? -level : level, false, curves);
}

std::vector<CurveSource> Program::curves() const {
    std::vector<CurveSource> curves;
    curvesAt(int(nodes_.size()) - 1, 0, curves);
    return curves;
}
}
