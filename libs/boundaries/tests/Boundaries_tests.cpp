#include <lattice-test/Tests.hpp>
// Space and geometry on the CPU: no runtime, no GPU.
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <boundaries/Space.hpp>
#include <boundariescpu/Checks.hpp>
#include <boundariescpu/Geometry.hpp>
#include <boundariescpu/Walls.hpp>
#include <tasks/Pool.hpp>
#include <boundariescpu/Wrap.hpp>
#include <lattice-tools/Exception.hpp>

using namespace Boundaries;
using namespace Boundaries::Cpu;

namespace {

bool near(float a, float b, float tolerance = 1e-5f) { return std::abs(a - b) <= tolerance; }
bool near(glm::vec3 a, glm::vec3 b, float tolerance = 1e-4f) { return glm::length(a - b) <= tolerance; }

template<class F>
bool throws(F&& f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

/// Columns of particles as a part of fields keeps them.
struct Particles {
    explicit Particles(size_t n) : data(9 * n, 0.0f) {
        const auto column = [&](size_t k) { return std::span(data).subspan(k * n, n); };
        x = column(0), y = column(1), z = column(2);
        vx = column(3), vy = column(4), vz = column(5);
        fx = column(6), fy = column(7), fz = column(8);
    }
    static void fill(std::span<float> column, std::initializer_list<float> values) {
        std::copy(values.begin(), values.end(), column.begin());
    }
    glm::vec3 position(size_t i) const { return {x[i], y[i], z[i]}; }
    glm::vec3 velocity(size_t i) const { return {vx[i], vy[i], vz[i]}; }
    /// Rows [begin, end) for the walls.
    Walls::Columns rows(size_t begin, size_t end) const {
        const auto cut = [&](std::span<float> column) { return column.subspan(begin, end - begin); };
        return {cut(x), cut(y), cut(z), cut(vx), cut(vy), cut(vz)};
    }
    Walls::Columns rows() const { return rows(0, x.size()); }
    void addForces(const Walls& walls, size_t begin, size_t end) const {
        const auto cut = [&](std::span<float> column) { return column.subspan(begin, end - begin); };
        walls.addForces(cut(x), cut(y), cut(z), cut(fx), cut(fy), cut(fz));
    }
    void addForces(const Walls& walls) const { addForces(walls, 0, x.size()); }

    std::vector<float> data;
    std::span<float> x, y, z, vx, vy, vz, fx, fy, fz;
};

TEST(Boundaries_spaceWrapsAndTakesMinimumImage, Lattice::Fixture) {
    const Space space{{0, 0, 0}, {10, 10, 10}, {true, false, true}};
    REQUIRE((near(space.wrap({23.5f, 0, 0}).x, 3.5f) && near(space.wrap({-0.5f, 0, 0}).x, 9.5f)),
            "wrap from several periods away");
    REQUIRE((space.wrap({10.0f, 0, 0}).x == 0.0f), "the upper bound wraps to the lower one");
    REQUIRE((space.wrap({0, 23.5f, 0}).y == 23.5f), "a non-periodic axis is untouched");
    REQUIRE((near(space.minimumImage({9, 9, -6}), {-1, 9, 4})), "minimum image on periodic axes only");
    REQUIRE((space.contains({0, 0, 0}) && !space.contains({10, 5, 5})), "half-open box");

    Particles p(3);
    Particles::fill(p.x, {23.5f, -0.5f, 3});
    Particles::fill(p.y, {1, 2, 3});
    Particles::fill(p.z, {-7, 15, 0});
    wrapPositions(space, p.x.first(2), p.y.first(2), p.z.first(2));
    REQUIRE((near(p.x[0], 3.5f) && near(p.x[1], 9.5f) && near(p.z[0], 3) && near(p.z[1], 5) && p.y[1] == 2),
            "columns wrap like points");
    REQUIRE((p.x[2] == 3 && p.z[2] == 0), "rows past the count are untouched");
    REQUIRE((throws([] { Space{{0, 0, 0}, {1, 0, 1}}; })), "zero size is rejected");
}

TEST(Boundaries_primitivesGiveExactDistances, Lattice::Fixture) {
    const Geometry sphere{Shape::sphere(1)};
    REQUIRE((near(sphere.distance({0, 0, 0}), 1) && near(sphere.distance({2, 0, 0}), -1)),
            "sphere: positive inside the region, negative in the wall");

    const Geometry box{Shape::box({1, 2, 3})};
    REQUIRE((near(box.distance({0, 0, 0}), 1) && near(box.distance({2, 0, 0}), -1)), "box faces");
    REQUIRE((near(box.distance({2, 3, 0}), -std::sqrt(2.0f))), "box edge");

    const Geometry capsule{Shape::capsule({0, -1, 0}, {0, 1, 0}, 0.5f)};
    REQUIRE((near(capsule.distance({0, 0, 0}), 0.5f) && near(capsule.distance({0, 2, 0}), -0.5f)), "capsule");

    const Geometry cylinder{Shape::cylinder(1, 1)};
    REQUIRE((near(cylinder.distance({0, 1.5f, 0}), -0.5f) && near(cylinder.distance({2, 0, 0}), -1)), "cylinder");

    const Geometry floor{Shape::halfSpace({0, 2, 0}, 0)};
    REQUIRE((near(floor.distance({0, -2, 0}), 2) && near(floor.distance({0, 3, 0}), -3)), "half-space");

    const Geometry pipe{Shape::infiniteCylinder(1)};
    REQUIRE((near(pipe.distance({0, 100, 0}), 1)), "infinite cylinder along y");

    REQUIRE((throws([] { Shape::sphere(0); }) && throws([] { Shape::box({1, -1, 1}); })), "invalid sizes");
}

TEST(Boundaries_booleansAndBlends, Lattice::Fixture) {
    const auto two = [] { return Shape::sphere(1) | std::move(Shape::sphere(1)).translated({3, 0, 0}); };
    REQUIRE((near(Geometry{two()}.distance({3, 0, 0}), 1)), "union keeps both spheres");

    // Box minus a sphere: the hole is wall; next to it the hole's surface is the nearest.
    const Geometry holed{Shape::box({1, 1, 1}) - Shape::sphere(0.5f)};
    REQUIRE((near(holed.distance({0, 0, 0}), -0.5f) && near(holed.distance({0.75f, 0, 0}), 0.25f)), "subtraction");

    const Geometry lens{Shape::sphere(1) & std::move(Shape::sphere(1)).translated({1, 0, 0})};
    REQUIRE((near(lens.distance({0.5f, 0, 0}), 0.5f) && lens.distance({-0.5f, 0, 0}) < 0), "intersection");

    // A blend only adds material between the shapes.
    const Geometry blended{
        Shape::smoothUnion(Shape::sphere(1), std::move(Shape::sphere(1)).translated({2.5f, 0, 0}), 1)};
    REQUIRE((blended.distance({1.25f, 0, 0}) >
             Geometry{Shape::sphere(1) | std::move(Shape::sphere(1)).translated({2.5f, 0, 0})}.distance({1.25f, 0, 0})),
            "smooth union fills the gap");

    REQUIRE((near(Geometry{std::move(Shape::box({1, 1, 1})).inflated(0.1f)}.distance({0, 0, 0}), 1.1f)), "inflation");
    // Rounding keeps the size: the faces stay, the corner is a sphere of the radius.
    const Geometry rounded{std::move(Shape::box({1, 1, 1})).rounded(0.2f)};
    REQUIRE((near(rounded.distance({0, 0, 0}), 1) && near(rounded.distance({1, 0.5f, 0}), 0) &&
             near(rounded.distance({1, 1, 1}), 0.2f - std::sqrt(3.0f) * 0.2f)),
            "rounding in the size");
    // A hole is cut the other way: it keeps its size too, the box around it rounds.
    const Geometry roundedHole{(Shape::box({1, 1, 1}) - Shape::sphere(0.5f)).rounded(0.2f)};
    REQUIRE((near(roundedHole.distance({0.5f, 0, 0}), 0) && near(roundedHole.distance({1, 0, 0.5f}), 0)),
            "rounding a difference");
    // A larger rounding over a smaller one is the larger one.
    const Geometry twice{std::move(std::move(Shape::box({1, 1, 1})).rounded(0.1f)).rounded(0.3f)};
    const Geometry once{std::move(Shape::box({1, 1, 1})).rounded(0.3f)};
    REQUIRE((near(twice.distance({1, 1, 1}), once.distance({1, 1, 1}))), "nested rounding");
    REQUIRE((throws([] { std::move(Shape::box({1, 0.1f, 1})).rounded(0.2f); })), "radius larger than the shape");
    const Geometry layer{std::move(Shape::sphere(1)).shell(0.1f)};
    REQUIRE((near(layer.distance({1, 0, 0}), 0.1f) && near(layer.distance({0, 0, 0}), -0.9f)), "shell");
}

TEST(Boundaries_transformsKeepDistancesExact, Lattice::Fixture) {
    const Geometry moved{std::move(Shape::sphere(1)).scaled(2).translated({5, 0, 0})};
    REQUIRE((near(moved.distance({5, 0, 0}), 2) && near(moved.distance({8, 0, 0}), -1)), "scale then move");

    const auto quarter = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 0, 1));
    const Geometry turned{std::move(Shape::box({1, 0.5f, 0.5f})).rotated(quarter)};
    REQUIRE((near(turned.distance({0, 0.9f, 0}), 0.1f) && turned.distance({0.9f, 0, 0}) < 0), "rotation");

    // Distance parameters of operations scale with the shape.
    const Geometry big{std::move(std::move(Shape::box({1, 1, 1})).inflated(0.1f)).scaled(2)};
    REQUIRE((near(big.distance({0, 0, 0}), 2.2f)), "inflation radius scales");
    const Geometry scaledRound{std::move(std::move(Shape::box({1, 1, 1})).scaled(2)).rounded(0.4f)};
    REQUIRE((near(scaledRound.distance({2, 1, 0}), 0) &&
             near(scaledRound.distance({2, 2, 2}), 0.4f - std::sqrt(3.0f) * 0.4f)),
            "rounding a scaled primitive");
}

TEST(Boundaries_facesOfTheSurface, Lattice::Fixture) {
    // A rounded box: its faces, the strips of its edges and its corners are faces of their own.
    const Geometry box{std::move(Shape::box({1, 1, 1})).rounded(0.3f)};
    const uint32_t top = box.face({0, 1, 0}), side = box.face({1, 0, 0}), strip = box.face({0.95f, 0.95f, 0});
    REQUIRE((top == faceOf(0, 1 + 3 * 2 + 9) && side == faceOf(0, 2 + 3 + 9) && strip == faceOf(0, 2 + 6 + 9)),
            "faces and an edge strip of a box");
    REQUIRE((box.face({0.95f, 0.95f, 0.95f}) == faceOf(0, 26) && box.face({0.5f, 1, 0.2f}) == top),
            "a corner; a face is the same along it");
    // A cylinder: side, caps and rims; a capsule: body and caps.
    const Geometry cylinder{std::move(Shape::cylinder(1, 1)).rounded(0.2f)};
    REQUIRE((cylinder.face({1, 0, 0}) == faceOf(0, 0) && cylinder.face({0, 1, 0}) == faceOf(0, 2) &&
             cylinder.face({0, -1, 0}) == faceOf(0, 1) && cylinder.face({0.95f, 0.95f, 0}) == faceOf(0, 4)),
            "parts of a cylinder");
    const Geometry capsule{Shape::capsule({0, -1, 0}, {0, 1, 0}, 0.5f)};
    REQUIRE((capsule.face({0.5f, 0, 0}) == faceOf(0, 0) && capsule.face({0, -1.5f, 0}) == faceOf(0, 1) &&
             capsule.face({0, 1.5f, 0}) == faceOf(0, 2)),
            "parts of a capsule");
    // Booleans keep the face of the surface they keep; a blend is its own face; a shell has two sides.
    const Geometry holed{Shape::box({1, 1, 1}) - Shape::sphere(0.5f)};
    REQUIRE((holed.face({0.5f, 0, 0}) == faceOf(1, 0) && holed.face({1, 0, 0}) == faceOf(0, 2 + 3 + 9)),
            "a difference");
    const Geometry blended{
        Shape::smoothUnion(Shape::sphere(1), std::move(Shape::sphere(1)).translated({1.8f, 0, 0}), 0.5f)};
    REQUIRE((blended.face({0.9f, 0.8f, 0}) == faceOf(2, 0) && blended.face({-1, 0, 0}) == faceOf(0, FaceHalf) &&
             blended.face({2.8f, 0, 0}) == faceOf(1, 0)),
            "a blend");
    const Geometry layer{std::move(Shape::sphere(1)).shell(0.1f)};
    REQUIRE((layer.face({1.1f, 0, 0}) == faceOf(0, 0) && layer.face({0.9f, 0, 0}) == (faceOf(0, 0) | FaceSide)),
            "sides of a shell");
    // Seams of closed surfaces: two halves of a sphere, of a cylinder's side and rim, of a capsule.
    const Geometry ball{Shape::sphere(1)};
    REQUIRE((ball.face({1, 0, 0}) == faceOf(0, 0) && ball.face({-1, 0, 0}) == faceOf(0, FaceHalf)), "a sphere's seam");
    REQUIRE((cylinder.face({-1, 0, 0}) == faceOf(0, FaceHalf) &&
             cylinder.face({-0.95f, 0.95f, 0}) == faceOf(0, 4 | FaceHalf) &&
             cylinder.face({-0.3f, 1, 0}) == faceOf(0, 2)),
            "a cylinder's seam: its side and rims, not its caps");
    REQUIRE((capsule.face({0, 0, 0.5f}) != capsule.face({0, 0, -0.5f}) &&
             capsule.face({0, 1.4f, 0.2f}) != capsule.face({0, 1.4f, -0.2f})),
            "a capsule's seam: its body and caps");
}

TEST(Boundaries_materialOfTheNearestSurface, Lattice::Fixture) {
    const Geometry holed{std::move(Shape::box({1, 1, 1})).material(1) - std::move(Shape::sphere(0.5f)).material(2)};
    REQUIRE((holed.sample({0.6f, 0, 0}).material == 2 && holed.sample({0.95f, 0, 0}).material == 1),
            "material follows the surface that decides the distance");
    const Geometry turning{std::move(Shape::sphere(1)).motion(3)};
    REQUIRE((turning.sample({0, 0, 0}).motion == 3), "motion index is carried like material");
}

TEST(Boundaries_normalsPointIntoTheRegion, Lattice::Fixture) {
    const Geometry sphere{Shape::sphere(1)};
    REQUIRE((near(sphere.normal({0.5f, 0, 0}), {-1, 0, 0}, 1e-3f)), "toward the centre, away from the wall");
    const Geometry floor{Shape::halfSpace({0, 1, 0}, 0)};
    REQUIRE((near(floor.normal({3, -1, 7}), {0, -1, 0}, 1e-3f)), "half-space normal");
}

TEST(Boundaries_analyticNormalsMatchTheDistance, Lattice::Fixture) {
    const auto turn = glm::angleAxis(glm::radians(40.0f), glm::normalize(glm::vec3(1, 2, 0)));
    const Shape shapes[] = {
        Shape::sphere(1.2f),
        Shape::box({1, 0.7f, 1.4f}),
        Shape::capsule({-1, 0, 0}, {1, 0.5f, 0}, 0.4f),
        Shape::cylinder(0.8f, 1.1f),
        Shape::halfSpace({0.3f, 1, 0.2f}, 0.5f),
        Shape::infiniteCylinder(0.9f),
        Shape::box({1.5f, 1.5f, 1.5f}) - Shape::sphere(1),
        Shape::smoothUnion(Shape::sphere(0.8f), std::move(Shape::sphere(0.8f)).translated({1.2f, 0, 0}), 0.5f),
        std::move(Shape::sphere(1.2f)).shell(0.15f),
        std::move(std::move(Shape::box({1, 0.3f, 0.5f})).rotated(turn)).scaled(1.5f),
    };
    std::mt19937 random(11);
    std::uniform_real_distribution<float> coordinate(-2.5f, 2.5f);
    for (const auto& shape : shapes) {
        const Geometry geometry{shape};
        size_t agree = 0, total = 0;
        for (int i = 0; i < 500; ++i) {
            const glm::vec3 p(coordinate(random), coordinate(random), coordinate(random));
            // Central differences in double steps of 1e-3: away from edges they agree.
            const float h = 1e-3f;
            const glm::vec3 numeric(
                geometry.distance(p + glm::vec3(h, 0, 0)) - geometry.distance(p - glm::vec3(h, 0, 0)),
                geometry.distance(p + glm::vec3(0, h, 0)) - geometry.distance(p - glm::vec3(0, h, 0)),
                geometry.distance(p + glm::vec3(0, 0, h)) - geometry.distance(p - glm::vec3(0, 0, h)));
            if (glm::length(numeric) < 1e-6f) continue;
            ++total;
            agree += glm::dot(glm::normalize(numeric), geometry.normal(p)) > 0.999f;
        }
        // Points on medial surfaces (edges of boxes, blends) may disagree: allow a few.
        REQUIRE((agree * 100 >= total * 97), "analytic normals agree with differences of the distance");
    }
}

TEST(Boundaries_batchesMatchPointsAndStayLipschitz, Lattice::Fixture) {
    const Geometry geometry{(Shape::box({2, 2, 2}) - Shape::sphere(1)) |
                            std::move(Shape::capsule({0, 0, 0}, {3, 0, 0}, 0.3f)).translated({0, 1, 0})};
    std::mt19937 random(7);
    std::uniform_real_distribution<float> coordinate(-3, 3);
    std::vector<float> x(200), y(200), z(200), d(200);
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = coordinate(random), y[i] = coordinate(random), z[i] = coordinate(random);
    geometry.evaluate(x, y, z, d); // 200 points: spans several blocks
    bool same = true, lipschitz = true;
    for (size_t i = 0; i < x.size(); ++i) {
        same &= near(d[i], geometry.distance({x[i], y[i], z[i]}));
        if (i > 0) {
            const float step = glm::length(glm::vec3(x[i] - x[i - 1], y[i] - y[i - 1], z[i] - z[i - 1]));
            lipschitz &= std::abs(d[i] - d[i - 1]) <= step + 1e-4f;
        }
    }
    REQUIRE((same), "block evaluation equals point evaluation");
    REQUIRE((lipschitz), "exact operations never change faster than distance");
    REQUIRE((geometry.program().depth == 2), "stack depth of (box − sphere) ∪ capsule");
}

TEST(Boundaries_hardWallsReflect, Lattice::Fixture) {
    const Geometry sphere{Shape::sphere(1)};
    const Walls walls{sphere};
    Particles p(2);
    Particles::fill(p.x, {1.2f, 0.5f});
    Particles::fill(p.vx, {1, 1});
    walls.constrain(p.rows());
    REQUIRE((near(glm::length(p.position(0)), 1.0f, 1e-4f) && sphere.distance(p.position(0)) >= -1e-5f),
            "a particle in the wall is moved onto the surface");
    REQUIRE((near(p.velocity(0), {-1, 0, 0})), "normal velocity reflected, speed kept (elastic)");
    REQUIRE((p.x[1] == 0.5f && p.vx[1] == 1), "particles inside the region are untouched");

    const Walls damped{sphere, {Laws::Hard::make(0.5f)}};
    Particles q(1);
    Particles::fill(q.x, {1.1f});
    Particles::fill(q.vx, {2});
    Particles::fill(q.vy, {1});
    damped.constrain(q.rows());
    REQUIRE((near(q.velocity(0), {-1, 1, 0})), "restitution scales only the normal velocity");
}

TEST(Boundaries_softWallsPushBack, Lattice::Fixture) {
    // Region y <= 10: the wall is above. Layer 1 thick, harmonic.
    const Geometry ceiling{Shape::halfSpace({0, 1, 0}, 10)};
    const auto soft = Laws::Soft::make(2, 1, 2);
    const Walls walls{ceiling, {soft}};
    Particles p(3);
    Particles::fill(p.y, {9.5f, 8.0f, 9.9f});
    p.addForces(walls);
    REQUIRE((near(p.fy[0], -1.0f) && p.fy[1] == 0.0f), "harmonic: F = k (range − d), zero outside the layer");

    // Force is minus the potential gradient (numerical check at y = 9.9).
    const float h = 1e-3f;
    const float dU = Laws::Soft::potential(ceiling.distance({0, 9.9f + h, 0}), soft) -
                     Laws::Soft::potential(ceiling.distance({0, 9.9f - h, 0}), soft);
    REQUIRE((near(p.fy[2], -dU / (2 * h), 1e-2f)), "F = −dU/dy");

    REQUIRE((throws([&] { Walls{ceiling, {Laws::Soft::make(0, 1)}}; })), "invalid soft parameters");
    REQUIRE((throws([&] { Walls{Geometry{std::move(Shape::sphere(1)).material(3)}}; })), "missing material");
}

TEST(Boundaries_materialsChooseTheLaw, Lattice::Fixture) {
    // Box with a hole: box faces soft, the hole hard.
    const Geometry holed{std::move(Shape::box({2, 2, 2})).material(0) - std::move(Shape::sphere(0.5f)).material(1)};
    const Walls walls{holed, {Laws::Soft::make(1, 0.5f), Laws::Hard::make()}};
    Particles p(2);
    Particles::fill(p.x, {1.8f, 0.4f});
    Particles::fill(p.vx, {0, 1});
    p.addForces(walls);
    walls.constrain(p.rows());
    REQUIRE((p.fx[0] < 0 && p.vx[0] == 0), "near a box face: soft force, no reflection");
    REQUIRE((p.fx[1] == 0 && near(p.x[1], 0.5f, 1e-4f) && p.vx[1] > 0), "in the hole: pushed out and reflected");
}

TEST(Boundaries_wallsCoverEveryChunk, Lattice::Fixture) {
    const Geometry sphere{Shape::sphere(1)};
    const Walls walls{sphere};
    Particles p(1000); // several chunks of 256
    for (size_t i = 0; i < p.x.size(); ++i) p.x[i] = 1.5f, p.vx[i] = 1;
    walls.constrain(p.rows());
    bool all = true;
    for (size_t i = 0; i < p.x.size(); ++i) all &= near(p.x[i], 1.0f, 1e-4f) && p.vx[i] < 0;
    REQUIRE((all), "every chunk is processed");
}

/// Stages over partitions on a pool give the same particles as one pass over all rows.
TEST(Boundaries_partitionsMatchOnePass, Lattice::Fixture) {
    const Geometry geometry{Shape::capsule({0, -2, 0}, {0, 2, 0}, 1.8f) - Shape::sphere(0.5f)};
    const Walls walls{geometry, {Laws::Hard::make(0.8f), Laws::Soft::make(10, 0.5f, 6)}};
    const Walls soft{geometry, {Laws::Soft::make(10, 0.5f, 6)}};
    std::mt19937 random(9);
    std::uniform_real_distribution<float> coordinate(-2.5f, 2.5f), speed(-1, 1);
    Particles serial(10'000), parallel(10'000);
    for (size_t i = 0; i < serial.x.size(); ++i) {
        const float x = coordinate(random), y = coordinate(random), z = coordinate(random), v = speed(random);
        for (auto* p : {&serial, &parallel})
            p->x[i] = x, p->y[i] = y, p->z[i] = z, p->vx[i] = v, p->vy[i] = -v, p->vz[i] = v;
    }
    walls.constrain(serial.rows());
    serial.addForces(soft);
    Tasks::Pool pool{4};
    pool.forPartitions(parallel.x.size(), 4,
                       [&](size_t begin, size_t end) { walls.constrain(parallel.rows(begin, end)); });
    pool.forPartitions(parallel.x.size(), 4, [&](size_t begin, size_t end) { parallel.addForces(soft, begin, end); });
    bool same = true;
    for (size_t i = 0; i < serial.x.size(); ++i)
        same &= serial.position(i) == parallel.position(i) && serial.velocity(i) == parallel.velocity(i) &&
                serial.fx[i] == parallel.fx[i] && serial.fy[i] == parallel.fy[i] && serial.fz[i] == parallel.fz[i];
    REQUIRE((same), "partitions on a pool give exactly one pass");
}

TEST(Boundaries_periodicSeamsAreChecked, Lattice::Fixture) {
    const Space space{{-5, -5, -5}, {10, 10, 10}, {true, false, false}};
    const auto alongX = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 0, 1));
    checkPeriodicSeams(space, Geometry{std::move(Shape::infiniteCylinder(2)).rotated(alongX)});
    REQUIRE((throws([&] { checkPeriodicSeams(space, Geometry{std::move(Shape::sphere(2)).translated({3, 0, 0})}); })),
            "an off-centre sphere tears at the periodic seam");
}

}
