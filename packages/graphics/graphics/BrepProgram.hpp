#pragma once

#include <optional>
#include <vector>
#include <TopoDS_Shape.hxx>
#include <boundaries/Program.hpp>
#include <boundaries/Space.hpp>
#include "ImplicitCurves.hpp"

namespace Brep {
struct CurveSource {
    TopoDS_Shape shape;
    bool tangent = false;
    std::optional<ImplicitIntersection> implicit;
};
// Internal expression tree reconstructed from the published postfix program. Levels are distributed through CSG,
// rather than offsetting its final B-rep: this preserves the actual Round and Shell formulas.
class Program {
public:
    Program(const Boundaries::Program&, const Boundaries::Space&);
    std::optional<TopoDS_Shape> solid() const;
    std::vector<CurveSource> curves() const;

private:
    struct Node {
        Boundaries::Instruction instruction;
        int first = -1, second = -1;
        bool analytic = true;
    };
    TopoDS_Shape at(int node, double level) const;
    Boundaries::Program expression(int node) const;
    void section(int first, double firstLevel, int second, double secondLevel, bool tangent,
                 std::vector<CurveSource>&) const;
    void curvesAt(int node, double level, std::vector<CurveSource>&) const;
    std::vector<Node> nodes_;
    Boundaries::Space space_;
};
}
