#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <cmath>
#include <filesystem>
#include <geometry/Field.hpp>
#include <geometry/ShapeNode.hpp>
#include <lattice-test/Tests.hpp>

using namespace Lattice;

TEST(GeometryPkg_parametricCsgTreeAndLiveRevision, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    packages.scanDirectory(project / "packages" / "geometry");
    packages.checkCandidates();
    REQUIRE(packages.loadCandidates() == 1, "Geometry package loads without root compose");

    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "root");
    const auto group = nodes.builder.add(root, runtime.blueprints.resolve("Geometry::Group"), "vessel");
    const auto box = nodes.builder.add(group, runtime.blueprints.resolve("Geometry::Box"), "body");
    const auto hole = nodes.builder.add(group, runtime.blueprints.resolve("Geometry::Sphere"), "cavity");
    nodes.ops.maintain();

    ExportsView exports{nodes};
    REQUIRE(nodes.exports.set(exports.find(box, "size"), Value{glm::vec3{40.0f, 40.0f, 40.0f}}));
    REQUIRE(nodes.exports.set(exports.find(hole, "radius"), Value{10.0f}));
    REQUIRE(nodes.exports.set(exports.find(hole, "op"), Value{std::string("subtract")}));
    nodes.ops.maintain();

    auto* groupApi = static_cast<Geometry::ShapeNodeAPI*>(
        nodes.factory.resolve(group, runtime.blueprints.id<Geometry::ShapeNodeAPI>()));
    REQUIRE(groupApi != nullptr);
    const uint64_t revBefore = groupApi->shapeRevision();
    const auto shape1 = groupApi->buildShape();
    REQUIRE(shape1.has_value());
    Geometry::Field field1(*shape1);
    // Center is carved out by the subtracted sphere (distance < 0); point (15, 0, 0) is inside the box outside the
    // hole.
    REQUIRE(field1.distance({0.0f, 0.0f, 0.0f}) < -9.0f, "subtracted cavity leaves origin outside");
    REQUIRE(field1.distance({15.0f, 0.0f, 0.0f}) > 4.0f, "point between cavity and box wall is inside");

    // Moving the cavity shifts the CSG result and bumps the parent group's revision automatically.
    REQUIRE(nodes.exports.set(exports.find(hole, "position"), Value{glm::vec3{15.0f, 0.0f, 0.0f}}));
    REQUIRE(groupApi->shapeRevision() != revBefore, "editing a child primitive bumps group shapeRevision");
    const auto shape2 = groupApi->buildShape();
    REQUIRE(shape2.has_value());
    Geometry::Field field2(*shape2);
    REQUIRE(field2.distance({0.0f, 0.0f, 0.0f}) > 4.0f && field2.distance({15.0f, 0.0f, 0.0f}) < -9.0f,
            "translated cavity moves the subtracted hole");

    // Validation rejects invalid dimensions and unknown CSG op.
    REQUIRE(!nodes.exports.set(exports.find(box, "size"), Value{glm::vec3{-1.0f, 10.0f, 10.0f}}));
    REQUIRE(!nodes.exports.set(exports.find(hole, "op"), Value{std::string("bogus")}));

    nodes.ops.destroyBranch(root);
}
