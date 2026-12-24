#include <Lattice/Composition.hpp>
#include <string>

#include <geometry/Primitives.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Geometry",
    .name = "Geometry",
    .description = "Composable parametric CSG/SDF shape primitives",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .autoStart = false,
};

namespace {

using namespace Geometry::Nodes;

template<class T>
void exportCommon(Lattice::ObjectBuild<T>& obj) {
    obj.param("position", &PrimitiveBase::position).setter([](T& self, glm::vec3 v) -> Lattice::ParamResult {
        self.setPosition(v);
        return {};
    });
    obj.param("rotation", &PrimitiveBase::rotation).setter([](T& self, glm::vec3 v) -> Lattice::ParamResult {
        self.setRotation(v);
        return {};
    });
    obj.param("scale", &PrimitiveBase::scale).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setScale(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("round", &PrimitiveBase::round).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setRound(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("shell", &PrimitiveBase::shell).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setShell(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("op", &PrimitiveBase::op)
        .setter([](T& self, const std::string& v) -> Lattice::ParamResult {
            if (auto r = self.setOp(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
            return {};
        })
        .choices({Geometry::CsgOpNames[0], Geometry::CsgOpNames[1], Geometry::CsgOpNames[2], Geometry::CsgOpNames[3]});
    obj.param("smooth", &PrimitiveBase::smoothRadius).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setSmooth(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("material", &PrimitiveBase::material).setter([](T& self, int64_t v) -> Lattice::ParamResult {
        if (auto r = self.setMaterial(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
}

auto composeBox(Lattice::NodeBuild& node) {
    auto obj = node.construct<BoxShape, Geometry::ShapeNodeAPI>();
    obj.param("size", &BoxShape::size).setter([](BoxShape& self, glm::vec3 v) -> Lattice::ParamResult {
        if (auto r = self.setSize(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composeSphere(Lattice::NodeBuild& node) {
    auto obj = node.construct<SphereShape, Geometry::ShapeNodeAPI>();
    obj.param("radius", &SphereShape::radius).setter([](SphereShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setRadius(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composeCylinder(Lattice::NodeBuild& node) {
    auto obj = node.construct<CylinderShape, Geometry::ShapeNodeAPI>();
    obj.param("radius", &CylinderShape::radius).setter([](CylinderShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setRadius(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("height", &CylinderShape::height).setter([](CylinderShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setHeight(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composeCapsule(Lattice::NodeBuild& node) {
    auto obj = node.construct<CapsuleShape, Geometry::ShapeNodeAPI>();
    obj.param("radius", &CapsuleShape::radius).setter([](CapsuleShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setRadius(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("length", &CapsuleShape::length).setter([](CapsuleShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setLength(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composePlane(Lattice::NodeBuild& node) {
    auto obj = node.construct<PlaneShape, Geometry::ShapeNodeAPI>();
    obj.param("normal", &PlaneShape::normal).setter([](PlaneShape& self, glm::vec3 v) -> Lattice::ParamResult {
        if (auto r = self.setNormal(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("offset", &PlaneShape::offset).setter([](PlaneShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setOffset(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composeTube(Lattice::NodeBuild& node) {
    auto obj = node.construct<TubeShape, Geometry::ShapeNodeAPI>();
    obj.param("radius", &TubeShape::radius).setter([](TubeShape& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setRadius(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

auto composeFormula(Lattice::NodeBuild& node) {
    auto obj = node.construct<FormulaShape, Geometry::ShapeNodeAPI>();
    obj.param("shape", &FormulaShape::shape)
        .setter([](FormulaShape& self, const std::string& v) -> Lattice::ParamResult {
            if (auto r = self.setShape(v); !r)
                return Lattice::reject(Lattice::ParamError::Invalid, r.error().message, r.error().begin, r.error().end,
                                       std::move(r.error().expected));
            return {};
        });
    exportCommon(obj);
    return obj;
}

auto composeGroup(Lattice::NodeBuild& node) {
    auto obj = node.construct<GroupShape, Geometry::ShapeNodeAPI>();
    obj.param("periodic", &GroupShape::periodic).setter([](GroupShape& self, glm::vec3 v) -> Lattice::ParamResult {
        if (auto r = self.setPeriodic(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommon(obj);
    return obj;
}

void configureGroup(Lattice::NodeConfigure node) {
    if (auto* g = node.self<GroupShape>()) g->setChildren(node.children<Geometry::ShapeNodeAPI>());
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<Geometry::ShapeNodeAPI, composeBox>("Box");
    pkg.impl<Geometry::ShapeNodeAPI, composeSphere>("Sphere");
    pkg.impl<Geometry::ShapeNodeAPI, composeCylinder>("Cylinder");
    pkg.impl<Geometry::ShapeNodeAPI, composeCapsule>("Capsule");
    pkg.impl<Geometry::ShapeNodeAPI, composePlane>("Plane");
    pkg.impl<Geometry::ShapeNodeAPI, composeTube>("Tube");
    pkg.impl<Geometry::ShapeNodeAPI, composeFormula>("Formula");
    pkg.impl<Geometry::ShapeNodeAPI, composeGroup>("Group", configureGroup);
}
