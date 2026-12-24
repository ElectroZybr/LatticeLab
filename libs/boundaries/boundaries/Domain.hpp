#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include <data/Array.hpp>
#include <data/Uniform.hpp>
#include <geometry/Field.hpp>
#include <geometry/Shape.hpp>
#include <geometry/ShapeNode.hpp>
#include <geometry/ShapeSource.hpp>
#include <geometry/ShapeText.hpp>
#include <geometry/Space.hpp>
#include <lattice-tools/Exception.hpp>

#include "Checks.hpp"
#include "SpaceBox.hpp"

namespace Boundaries {

/// Глубина стека программы геометрии на GPU (`GEOMETRY_DEPTH` в `Geometry.wgsl`).
constexpr uint32_t MaxGeometryDepth = 16;

/// The region of a simulation: the SDF shape of its vessel, with the text it was written as (Geometry::parseShape),
/// and the box it lives in — not set apart, but the bounds of the shape with a margin, one period along an axis it
/// repeats along. Publishes an immutable `Snapshot` lock-free so `Compute` and `Graphics` read it without locks.
class Domain final : public Geometry::ShapeSourceAPI {
public:
    struct Snapshot : Geometry::ShapeSnapshot { Geometry::Field geometry; };

    static constexpr std::string_view DefaultShape = "cube(10)";
    static constexpr float Margin = 0.05f;

    Domain() : Domain(*Geometry::parseShape(DefaultShape), std::string(DefaultShape)) {}

    /// Throws when the shape holds nothing, is open along an axis it does not repeat along, or tears at its seam.
    explicit Domain(const Geometry::Shape& shape, std::string text = {}) : shape(std::move(text)) {
        Geometry::Space space = spaceOf(shape);
        Geometry::Field geometry(shape);
        checkPeriodicSeams(space, geometry);
        auto program = geometry.program();
        validateProgram(program);
        spaceBox_.set(SpaceBox::from(space));
        code_.set(std::span(program.code));
        hostSnapshot_ = std::make_shared<Snapshot>(Snapshot{{space, std::move(program), 1}, std::move(geometry)});
        published_.store(hostSnapshot_, std::memory_order_release);
    }
    ~Domain() override {
        code_.close();
        spaceBox_.buffer().close();
    }
    Domain(const Domain&) = delete;
    Domain& operator=(const Domain&) = delete;

    /// The shape as the param shows it; change it with the setters.
    std::string shape;
    /// Внешняя периодичность при сборке формы из дочерних узлов `Geometry::ShapeNodeAPI` (0 — не периодична).
    glm::vec3 periodic{0.0f};

    std::expected<void, std::string> setPeriodic(glm::vec3 value) {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || value.x < 0.0f ||
            value.y < 0.0f || value.z < 0.0f)
            return std::unexpected("periodic components must be >= 0 and finite");
        const glm::vec3 prev = periodic;
        periodic = value;
        if (!shapeNodes_.empty()) {
            try {
                lastNodesRev_ = 0;
                (void)syncShapeNodes();
            } catch (const Lattice::ExceptionBase& error) {
                periodic = prev;
                return std::unexpected(std::string(error.what()));
            }
        }
        return {};
    }

    void setShapeNodes(std::vector<Geometry::ShapeNodeAPI*> nodes) {
        const bool hadNodes = hasSyncedNodes_;
        shapeNodes_ = std::move(nodes);
        hasSyncedNodes_ = false;
        if (!shapeNodes_.empty()) {
            (void)syncShapeNodes();
        } else if (hadNodes && !shape.empty()) {
            (void)setShapeText(shape);
        }
    }

    bool hasShapeNodes() const noexcept { return !shapeNodes_.empty(); }

    /// Пересобирает форму, если изменились дочерние узлы `ShapeNodeAPI` или их параметры.
    /// Возвращает `true`, если форма действительно обновилась. Текст `shape` сохраняется как fallback-формула.
    bool syncShapeNodes() {
        if (shapeNodes_.empty()) return false;
        const uint64_t rev = Geometry::combineShapeRevisions(shapeNodes_);
        if (hasSyncedNodes_ && rev == lastNodesRev_) return false;
        auto combined = Geometry::combineShapes(shapeNodes_);
        if (!combined) return false;
        Geometry::Shape next = std::move(*combined);
        if (!next.repeats() && glm::any(glm::greaterThan(periodic, glm::vec3(0.0f))))
            next = std::move(next).periodic(periodic);
        applyShape(next);
        lastNodesRev_ = rev;
        hasSyncedNodes_ = true;
        return true;
    }

    /// Форма текстом (parseShape); ошибка разбора — с местом и тем, что подошло бы; форма без коробки или с разрывом на
    /// шве — отказ всего текста. Прежняя форма остаётся.
    std::expected<void, Geometry::ShapeError> setShapeText(std::string_view text) {
        auto parsed = Geometry::parseShape(text);
        if (!parsed) return std::unexpected(std::move(parsed.error()));
        try {
            setShape(*parsed, std::string(text));
        } catch (const Lattice::ExceptionBase& error) {
            return std::unexpected(Geometry::ShapeError{.message = error.what(), .begin = 0, .end = text.size()});
        }
        return {};
    }

    /// Throws as the constructor; the old shape stays then.
    void setShape(const Geometry::Shape& value, std::string text = {}) {
        applyShape(value);
        shape = std::move(text);
    }

    static Geometry::Space spaceOf(const Geometry::Shape& shape) { return Geometry::spaceOf(shape, Margin); }

    const Geometry::Space& space() const noexcept { return hostSnapshot_->space; }
    const Geometry::Field& geometry() const noexcept { return hostSnapshot_->geometry; }
    uint64_t version() const noexcept { return hostSnapshot_->version; }
    Data::Uniform<SpaceBox>& spaceBox() noexcept { return spaceBox_; }
    Data::Array<Geometry::Instruction>& code() noexcept { return code_; }
    std::shared_ptr<const Snapshot> snapshot() const noexcept { return published_.load(std::memory_order_acquire); }
    std::shared_ptr<const Geometry::ShapeSnapshot> shapeSnapshot() const noexcept override {
        return published_.load(std::memory_order_acquire);
    }

private:
    void applyShape(const Geometry::Shape& value) {
        const Geometry::Space space = spaceOf(value);
        Geometry::Field geometry(value);
        checkPeriodicSeams(space, geometry);
        auto program = geometry.program();
        validateProgram(program);
        const uint64_t nextVersion = hostSnapshot_->version + 1;
        spaceBox_.set(SpaceBox::from(space));
        code_.set(std::span(program.code));
        auto next = std::make_shared<Snapshot>(Snapshot{{space, std::move(program), nextVersion}, std::move(geometry)});
        hostSnapshot_ = next;
        published_.store(std::move(next), std::memory_order_release);
    }

    static void validateProgram(const Geometry::Program& program) {
        using Error = Lattice::Exception<Domain>;
        if (program.code.empty()) throw Error("geometry program is empty");
        if (program.depth > MaxGeometryDepth)
            throw Error("geometry needs a stack of {}, max supported is {}", program.depth, MaxGeometryDepth);
    }

    Data::Uniform<SpaceBox> spaceBox_{};
    Data::Array<Geometry::Instruction> code_{1};
    std::shared_ptr<const Snapshot> hostSnapshot_;
    std::atomic<std::shared_ptr<const Snapshot>> published_;
    std::vector<Geometry::ShapeNodeAPI*> shapeNodes_;
    uint64_t lastNodesRev_ = 0;
    bool hasSyncedNodes_ = false;
};

} // namespace Boundaries
