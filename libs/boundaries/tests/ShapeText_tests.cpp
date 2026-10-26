#include <lattice-test/Tests.hpp>
// The shape language against the shapes built in code, and its errors.
#include <cmath>
#include <format>
#include <stdexcept>
#include <string>
#include <boundaries/ShapeText.hpp>
#include <boundariescpu/Geometry.hpp>

using namespace Boundaries;
using Boundaries::Cpu::Geometry;

namespace {

/// The text gives the same region as `expected`: equal distances over a grid around it.
void same(std::string_view text, const Shape& expected) {
    const auto parsed = parseShape(text);
    REQUIRE((parsed.has_value()),
            std::format("'{}' does not parse: {}", text, parsed ? std::string{} : parsed.error().message));
    const Geometry a{*parsed}, b{expected};
    for (float x = -3.0f; x <= 3.0f; x += 0.5f)
        for (float y = -3.0f; y <= 3.0f; y += 0.5f)
            for (float z = -3.0f; z <= 3.0f; z += 0.75f)
                REQUIRE((std::abs(a.distance({x, y, z}) - b.distance({x, y, z})) < 1e-5f),
                        std::format("'{}' differs from its shape at ({}, {}, {})", text, x, y, z));
}

/// The text is refused, the part at fault is [begin, end), and `expected` comes first.
void refused(std::string_view text, size_t begin, size_t end, std::string_view expected = {}) {
    const auto parsed = parseShape(text);
    REQUIRE((!parsed.has_value()), std::format("'{}' must be refused", text));
    const auto& error = parsed.error();
    REQUIRE((error.begin == begin && error.end == end),
            std::format("'{}': fault at [{}, {}), expected [{}, {}) — {}", text, error.begin, error.end, begin, end,
                        error.message));
    REQUIRE((expected.empty() || (!error.expected.empty() && error.expected.front() == expected)),
            std::format("'{}': '{}' expected first — {}", text, expected, error.message));
}

Shape moved(Shape shape, glm::vec3 offset) { return std::move(shape).translated(offset); }
}

TEST(Boundaries_shapeTextMatchesShapes, Lattice::Fixture) {
    same("sphere(1.5)", Shape::sphere(1.5f));
    same("cube(2)", Shape::box({1, 1, 1}));
    same("box(2, 4, 6)", Shape::box({1, 2, 3}));
    same("rectangle(2,4,6)", Shape::box({1, 2, 3}));
    same("cylinder(1, 2)", Shape::cylinder(1, 1));
    same("capsule(0.5, 2)", Shape::capsule({0, -1, 0}, {0, 1, 0}, 0.5f));
    same("halfspace(0, 1, 0, 0.5)", Shape::halfSpace({0, 1, 0}, 0.5f));
    same("tube(1)", Shape::infiniteCylinder(1));
    same("sphere(1) + move(sphere(1), 1.5, 0, 0)", Shape::sphere(1) | moved(Shape::sphere(1), {1.5f, 0, 0}));
    same("cube(2) & sphere(1.2)", Shape::box({1, 1, 1}) & Shape::sphere(1.2f));
    // & binds tighter than + and -; + and - go left to right.
    same("sphere(0.5) + cube(2) & sphere(1.2)", Shape::sphere(0.5f) | (Shape::box({1, 1, 1}) & Shape::sphere(1.2f)));
    same("cube(4) - sphere(1) - move(sphere(0.5), 1.5, 0, 0)",
         (Shape::box({2, 2, 2}) - Shape::sphere(1)) - moved(Shape::sphere(0.5f), {1.5f, 0, 0}));
    same("(cube(4) - sphere(1)) & sphere(1.8)", (Shape::box({2, 2, 2}) - Shape::sphere(1)) & Shape::sphere(1.8f));
    same("smooth(sphere(1), move(sphere(1), 2, 0, 0), 0.5)",
         Shape::smoothUnion(Shape::sphere(1), moved(Shape::sphere(1), {2, 0, 0}), 0.5f));
    same("rounded(cube(2), 0.2)", Shape::box({1, 1, 1}).rounded(0.2f));
    same("shell(sphere(1), 0.2)", Shape::sphere(1).shell(0.1f));
    same("rotate(capsule(0.2, 2), 0, 0, 90)",
         Shape::capsule({0, -1, 0}, {0, 1, 0}, 0.2f).rotated(glm::quat(glm::radians(glm::vec3(0, 0, 90)))));
    same("scale(sphere(1), 2)", Shape::sphere(1).scaled(2));
    same("  sphere( 1e0 )  ", Shape::sphere(1));
    same("rounded(cylinder(1.4, 2.8), 0.3) - smooth(sphere(0.5), rotate(capsule(0.15, 2.4), 0, 0, 90), 0.25)",
         Shape::cylinder(1.4f, 1.4f).rounded(0.3f) -
             Shape::smoothUnion(Shape::sphere(0.5f), Shape::capsule({-1.2f, 0, 0}, {1.2f, 0, 0}, 0.15f), 0.25f));
}

TEST(Boundaries_shapeTextReportsErrors, Lattice::Fixture) {
    refused("", 0, 0, "sphere");
    refused("cylindr(1, 2)", 0, 7, "cylinder");
    refused("sphere(1", 8, 8);
    refused("sphere(1, 2)", 8, 9);
    refused("cylinder(1)", 10, 11);
    refused("rounded(1, 2)", 8, 9, "sphere");
    refused("sphere(abc)", 7, 10);
    refused("sphere(0)", 0, 9);
    refused("sphere(1) $", 10, 11);
    refused("sphere(1) +", 11, 11, "sphere");
    refused("rounded(sphere(25) + cylindr(5, 100), 1)", 21, 28, "cylinder");
    REQUIRE((parseShape("cylindr(1, 2)").error().message.find("did you mean 'cylinder'") != std::string::npos),
            "a near name is suggested");
    REQUIRE((shapeSignatures().size() >= 13), "signatures of the language");
}
