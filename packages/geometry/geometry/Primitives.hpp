#pragma once

#include <cmath>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <geometry/ShapeNode.hpp>
#include <geometry/ShapeText.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Geometry::Nodes {

/// Общее состояние и модификаторы параметризуемого узла CSG-дерева.
class PrimitiveBase : public ShapeNodeAPI {
public:
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f}; // углы Эйлера в градусах (XYZ)
    float scale = 1.0f;
    float round = 0.0f;
    float shell = 0.0f;
    std::string op = "add";
    float smoothRadius = 0.0f;
    int64_t material = 0;

    CsgOp csgOp() const noexcept override { return csgOp_; }
    float smooth() const noexcept override { return smoothRadius; }
    uint64_t shapeRevision() const noexcept override { return revision_; }

    void setPosition(glm::vec3 v) noexcept {
        position = v;
        touch();
    }
    void setRotation(glm::vec3 deg) noexcept {
        rotation = deg;
        touch();
    }
    std::expected<void, std::string> setScale(float v) {
        if (!std::isfinite(v) || v <= 0.0f) return std::unexpected("scale must be positive and finite");
        scale = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setRound(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("round must be >= 0");
        round = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setShell(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("shell must be >= 0");
        shell = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setOp(const std::string& v) {
        const auto parsed = parseCsgOp(v);
        if (!parsed) return std::unexpected("unknown CSG op '" + v + "'");
        op = v;
        csgOp_ = *parsed;
        touch();
        return {};
    }
    std::expected<void, std::string> setSmooth(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("smooth must be >= 0");
        smoothRadius = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setMaterial(int64_t v) {
        if (v < 0 || v > 255) return std::unexpected("material index must be in [0, 255]");
        material = v;
        touch();
        return {};
    }

protected:
    void touch() noexcept { ++revision_; }

    Shape applyModifiers(Shape s) const {
        if (material > 0) s = std::move(s).material(static_cast<uint32_t>(material));
        if (round > 0.0f) s = std::move(s).rounded(round);
        if (shell > 0.0f) s = std::move(s).shell(shell);
        if (scale != 1.0f) s = std::move(s).scaled(scale);
        if (rotation != glm::vec3(0.0f)) s = std::move(s).rotated(glm::quat(glm::radians(rotation)));
        if (position != glm::vec3(0.0f)) s = std::move(s).translated(position);
        return s;
    }

    static bool positiveFinite(float v) noexcept { return std::isfinite(v) && v > 0.0f; }

private:
    CsgOp csgOp_ = CsgOp::Add;
    uint64_t revision_ = 1;
};

class BoxShape final : public PrimitiveBase {
public:
    glm::vec3 size{100.0f}; // полные габариты (Å)

    std::expected<void, std::string> setSize(glm::vec3 v) {
        if (!positiveFinite(v.x) || !positiveFinite(v.y) || !positiveFinite(v.z))
            return std::unexpected("box size components must be positive and finite");
        size = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(Shape::box(size * 0.5f)); }
};

class SphereShape final : public PrimitiveBase {
public:
    float radius = 50.0f;

    std::expected<void, std::string> setRadius(float v) {
        if (!positiveFinite(v)) return std::unexpected("sphere radius must be positive and finite");
        radius = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(Shape::sphere(radius)); }
};

class CylinderShape final : public PrimitiveBase {
public:
    float radius = 25.0f;
    float height = 100.0f; // полная высота вдоль локальной оси Y

    std::expected<void, std::string> setRadius(float v) {
        if (!positiveFinite(v)) return std::unexpected("cylinder radius must be positive and finite");
        radius = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setHeight(float v) {
        if (!positiveFinite(v)) return std::unexpected("cylinder height must be positive and finite");
        height = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(Shape::cylinder(radius, height * 0.5f)); }
};

class CapsuleShape final : public PrimitiveBase {
public:
    float radius = 20.0f;
    float length = 60.0f; // длина отрезка между центрами полусфер вдоль локальной оси Y

    std::expected<void, std::string> setRadius(float v) {
        if (!positiveFinite(v)) return std::unexpected("capsule radius must be positive and finite");
        radius = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setLength(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("capsule length must be >= 0");
        length = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override {
        const float h = length * 0.5f;
        return applyModifiers(Shape::capsule({0.0f, -h, 0.0f}, {0.0f, h, 0.0f}, radius));
    }
};

class PlaneShape final : public PrimitiveBase {
public:
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    float offset = 0.0f;

    std::expected<void, std::string> setNormal(glm::vec3 v) {
        const float len = glm::length(v);
        if (!std::isfinite(len) || len <= 1e-6f) return std::unexpected("plane normal must be non-zero");
        normal = v;
        touch();
        return {};
    }
    std::expected<void, std::string> setOffset(float v) {
        if (!std::isfinite(v)) return std::unexpected("plane offset must be finite");
        offset = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(Shape::halfSpace(normal, offset)); }
};

class TubeShape final : public PrimitiveBase {
public:
    float radius = 25.0f;

    std::expected<void, std::string> setRadius(float v) {
        if (!positiveFinite(v)) return std::unexpected("tube radius must be positive and finite");
        radius = v;
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(Shape::infiniteCylinder(radius)); }
};

class FormulaShape final : public PrimitiveBase {
public:
    std::string shape = "cube(100)";

    FormulaShape() : parsed_(*parseShape(shape)) {}

    std::expected<void, ShapeError> setShape(const std::string& text) {
        auto parsed = parseShape(text);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        shape = text;
        parsed_ = std::move(*parsed);
        touch();
        return {};
    }

    std::optional<Shape> buildShape() const override { return applyModifiers(parsed_); }

private:
    Shape parsed_;
};

class GroupShape final : public PrimitiveBase {
public:
    glm::vec3 periodic{0.0f}; // 0 — не периодична по оси; применяется снаружи группы

    std::expected<void, std::string> setPeriodic(glm::vec3 v) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || v.x < 0.0f || v.y < 0.0f || v.z < 0.0f)
            return std::unexpected("periodic components must be >= 0 and finite");
        periodic = v;
        touch();
        return {};
    }

    void setChildren(std::vector<ShapeNodeAPI*> children) noexcept {
        children_ = std::move(children);
        touch();
    }

    uint64_t shapeRevision() const noexcept override {
        uint64_t h = PrimitiveBase::shapeRevision();
        h ^= combineShapeRevisions(children_) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return h;
    }

    std::optional<Shape> buildShape() const override {
        auto combined = combineShapes(children_);
        if (!combined) return std::nullopt;
        Shape out = applyModifiers(std::move(*combined));
        if (glm::any(glm::greaterThan(periodic, glm::vec3(0.0f)))) out = std::move(out).periodic(periodic);
        return out;
    }

private:
    std::vector<ShapeNodeAPI*> children_;
};

} // namespace Geometry::Nodes
