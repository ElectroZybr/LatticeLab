#pragma once

#include <cmath>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <geometry/Field.hpp>
#include <geometry/ShapeNode.hpp>
#include <geometry/ShapeSource.hpp>
#include <glm/glm.hpp>
#include <lattice-tools/Exception.hpp>
#include <particledynamics/ParticleSink.hpp>

#include "Algorithms.hpp"
#include "GeneratorAPI.hpp"

namespace Generators::Nodes {

/// Общие параметры и выбор области (дочерние `Geometry::ShapeNodeAPI` или сосуд из Context).
class GeneratorNodeBase : public GeneratorAPI {
public:
    bool isEnabled = true;
    std::string element; // пусто → индекс 0; иначе имя элемента из AtomData
    float speed = 1.0f;
    glm::vec3 drift{0.0f};
    float margin = 0.5f;
    int64_t seed = 1;
    bool clipToVessel = true;

    bool enabled() const noexcept override { return isEnabled; }

    void setRegionNodes(std::vector<Geometry::ShapeNodeAPI*> nodes) noexcept { regionNodes_ = std::move(nodes); }

    std::expected<void, std::string> setSpeed(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("speed must be >= 0 and finite");
        speed = v;
        return {};
    }
    std::expected<void, std::string> setMargin(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("margin must be >= 0 and finite");
        margin = v;
        return {};
    }

protected:
    struct Region {
        Geometry::Space space;
        Geometry::Field field;
        std::optional<Geometry::Field> clipField;
        std::optional<Geometry::Space> clipSpace;
    };

    uint32_t resolveDataId(const ParticleDynamics::ParticleSinkAPI& sink) const {
        if (element.empty()) return 0u;
        const auto id = sink.resolveElement(element);
        if (!id) throw Lattice::Exception<GeneratorNodeBase>("unknown element '{}'", element);
        return *id;
    }

    Region resolveRegion(const Geometry::ShapeSnapshot* vessel) const {
        if (!regionNodes_.empty()) {
            auto combined = Geometry::combineShapes(regionNodes_);
            if (!combined) throw Lattice::Exception<GeneratorNodeBase>("generator region children produce empty shape");
            Geometry::Space sp = Geometry::spaceOf(*combined, 0.0f);
            Geometry::Field fld(*combined);
            std::optional<Geometry::Field> clip;
            std::optional<Geometry::Space> clipSp;
            if (clipToVessel && vessel && !vessel->program.code.empty()) {
                clip.emplace(vessel->program);
                clipSp = vessel->space;
            }
            return {sp, std::move(fld), std::move(clip), clipSp};
        }
        if (vessel && !vessel->program.code.empty())
            return {vessel->space, Geometry::Field(vessel->program), std::nullopt, std::nullopt};
        throw Lattice::Exception<GeneratorNodeBase>(
            "generator has neither child Geometry::ShapeNodeAPI nor mounted Geometry::ShapeSourceAPI");
    }

private:
    std::vector<Geometry::ShapeNodeAPI*> regionNodes_;
};

class RandomFillNode final : public GeneratorNodeBase {
public:
    int64_t count = 1000;
    float spacing = 2.0f;

    std::expected<void, std::string> setCount(int64_t v) {
        if (v < 0 || static_cast<size_t>(v) > kMaxGeneratedAtoms)
            return std::unexpected("count out of range [0, 10000000]");
        count = v;
        return {};
    }
    std::expected<void, std::string> setSpacing(float v) {
        if (!std::isfinite(v) || v < 0.0f) return std::unexpected("spacing must be >= 0 and finite");
        spacing = v;
        return {};
    }

    ParticleDynamics::ParticleBatch build(const Geometry::ShapeSnapshot* vessel,
                                          const ParticleDynamics::ParticleSinkAPI& sink) const override {
        const Region reg = resolveRegion(vessel);
        return generateRandom(reg.space, reg.field,
                              {.count = static_cast<size_t>(count),
                               .margin = margin,
                               .speed = speed,
                               .drift = drift,
                               .spacing = spacing,
                               .seed = static_cast<uint32_t>(seed),
                               .dataId = resolveDataId(sink)},
                              reg.clipField ? &(*reg.clipField) : nullptr, reg.clipSpace ? &(*reg.clipSpace) : nullptr);
    }
};

class LatticeFillNode final : public GeneratorNodeBase {
public:
    std::string lattice = "fcc";
    float spacing = 5.0f;

    std::expected<void, std::string> setLattice(const std::string& v) {
        const auto parsed = parseLatticeKind(v);
        if (!parsed) return std::unexpected("unknown lattice '" + v + "' (expected sc, bcc, fcc)");
        lattice = v;
        kind_ = *parsed;
        return {};
    }
    std::expected<void, std::string> setSpacing(float v) {
        if (!std::isfinite(v) || v <= 0.0f) return std::unexpected("spacing must be positive and finite");
        spacing = v;
        return {};
    }

    ParticleDynamics::ParticleBatch build(const Geometry::ShapeSnapshot* vessel,
                                          const ParticleDynamics::ParticleSinkAPI& sink) const override {
        const Region reg = resolveRegion(vessel);
        return generateLattice(reg.space, reg.field,
                               {.kind = kind_,
                                .spacing = spacing,
                                .margin = margin,
                                .speed = speed,
                                .drift = drift,
                                .seed = static_cast<uint32_t>(seed),
                                .dataId = resolveDataId(sink)},
                               reg.clipField ? &(*reg.clipField) : nullptr);
    }

private:
    LatticeKind kind_ = LatticeKind::Fcc;
};

/// Корневой координатор ветки `Generators`: собирает пакеты всех активных дочерних генераторов
/// и отправляет их в смонтированный через Context `ParticleDynamics::ParticleSinkAPI`.
class SceneGenerator final {
public:
    SceneGenerator() = default;

    bool generateOnStart = false;

    void setTargets(ParticleDynamics::ParticleSinkAPI* sink, const Geometry::ShapeSourceAPI* vessel,
                    bool ambiguousSink = false) noexcept {
        sink_ = sink;
        vessel_ = vessel;
        ambiguousSink_ = ambiguousSink;
    }

    void setGenerators(std::vector<GeneratorAPI*> generators) noexcept { generators_ = std::move(generators); }

    void generate() {
        auto& sink = requireSink();
        const auto snap = vessel_ ? vessel_->shapeSnapshot() : nullptr;
        ParticleDynamics::ParticleBatch combined;
        for (const GeneratorAPI* gen : generators_) {
            if (!gen || !gen->enabled()) continue;
            combined.append(gen->build(snap.get(), sink));
        }
        sink.replaceParticles(std::move(combined));
    }

    void appendOne(const GeneratorAPI& gen) {
        auto& sink = requireSink();
        const auto snap = vessel_ ? vessel_->shapeSnapshot() : nullptr;
        sink.appendParticles(gen.build(snap.get(), sink));
    }

    void clear() { requireSink().clearParticles(); }

    void maintain() {
        if (!generateOnStart || startupRan_ || !sink_ || generators_.empty()) return;
        startupRan_ = true;
        if (sink_->particleCount() == 0) generate();
    }

private:
    ParticleDynamics::ParticleSinkAPI& requireSink() const {
        if (sink_) return *sink_;
        if (ambiguousSink_)
            throw Lattice::Exception<SceneGenerator>(
                "multiple ParticleSinkAPI targets in Context; focus one simulation before generating");
        throw Lattice::Exception<SceneGenerator>("no ParticleSinkAPI target available in Context");
    }

    ParticleDynamics::ParticleSinkAPI* sink_ = nullptr;
    const Geometry::ShapeSourceAPI* vessel_ = nullptr;
    bool ambiguousSink_ = false;
    std::vector<GeneratorAPI*> generators_;
    bool startupRan_ = false;
};

} // namespace Generators::Nodes
