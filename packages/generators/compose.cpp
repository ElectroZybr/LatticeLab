#include <Lattice/Composition.hpp>
#include <string>

#include <generators/Nodes.hpp>
#include <geometry/ShapeNode.hpp>
#include <geometry/ShapeSource.hpp>
#include <particledynamics/ParticleSink.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Generators",
    .name = "Scene Generators",
    .description = "Composable particle scene generators (RandomFill, LatticeFill) over Geometry and ParticleSinkAPI",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .autoStart = false,
};

namespace {

using namespace Generators;
using namespace Generators::Nodes;

template<class T>
void exportCommonGeneratorParams(Lattice::ObjectBuild<T>& obj, Lattice::NodeBuild& node) {
    obj.param("enabled", &GeneratorNodeBase::isEnabled);
    obj.param("element", &GeneratorNodeBase::element);
    obj.param("speed", &GeneratorNodeBase::speed).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setSpeed(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("drift", &GeneratorNodeBase::drift);
    obj.param("margin", &GeneratorNodeBase::margin).setter([](T& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setMargin(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    obj.param("seed", &GeneratorNodeBase::seed);
    obj.param("clip_to_vessel", &GeneratorNodeBase::clipToVessel);

    if (auto owner = node.owner<SceneGenerator>(); owner) {
        obj.action("generate", [owner](T&) {
            if (owner) owner->generate();
        });
        obj.action("append", [owner](T& self) {
            if (owner) owner->appendOne(self);
        });
    }
}

auto composeRandom(Lattice::NodeBuild& node) {
    auto obj = node.construct<RandomFillNode, GeneratorAPI>();
    obj.param("count", &RandomFillNode::count)
        .setter([](RandomFillNode& self, int64_t v) -> Lattice::ParamResult {
            if (auto r = self.setCount(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
            return {};
        })
        .unit("count");
    obj.param("spacing", &RandomFillNode::spacing).setter([](RandomFillNode& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setSpacing(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommonGeneratorParams(obj, node);
    return obj;
}

auto composeLattice(Lattice::NodeBuild& node) {
    auto obj = node.construct<LatticeFillNode, GeneratorAPI>();
    obj.param("lattice", &LatticeFillNode::lattice)
        .setter([](LatticeFillNode& self, const std::string& v) -> Lattice::ParamResult {
            if (auto r = self.setLattice(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
            return {};
        })
        .choices({LatticeKindNames[0], LatticeKindNames[1], LatticeKindNames[2]});
    obj.param("spacing", &LatticeFillNode::spacing).setter([](LatticeFillNode& self, float v) -> Lattice::ParamResult {
        if (auto r = self.setSpacing(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
        return {};
    });
    exportCommonGeneratorParams(obj, node);
    return obj;
}

template<class T>
void configureGenerator(Lattice::NodeConfigure node) {
    if (auto* gen = node.self<T>()) gen->setRegionNodes(node.children<Geometry::ShapeNodeAPI>());
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<GeneratorAPI, composeRandom>("RandomFill", configureGenerator<RandomFillNode>);
    pkg.impl<GeneratorAPI, composeLattice>("LatticeFill", configureGenerator<LatticeFillNode>);
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto scene = root.construct<SceneGenerator>();
    scene.param("generate_on_start", &SceneGenerator::generateOnStart);
    scene.action("generate", &SceneGenerator::generate);
    scene.action("clear", &SceneGenerator::clear);
    scene.onMaintain(&SceneGenerator::maintain);
}

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* scene = root.self<SceneGenerator>();
    if (!scene) return;
    auto* sink = root.focus<ParticleDynamics::ParticleSinkAPI>();
    const bool ambiguous = !sink && root.candidates<ParticleDynamics::ParticleSinkAPI>().size() > 1;
    auto* vessel = root.focus<Geometry::ShapeSourceAPI>();
    scene->setTargets(sink, vessel, ambiguous);
    scene->setGenerators(root.children<GeneratorAPI>());
}
