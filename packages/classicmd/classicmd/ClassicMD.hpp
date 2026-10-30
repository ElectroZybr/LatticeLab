#pragma once

#include <atomic>
#include <chrono>

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <boundaries/BoundarySource.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <async/Progress.hpp>
#include <lattice-tools/Exception.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <transfercpu/Storage.hpp>
#include <glm/vec3.hpp>

#include "AtomData.hpp"
#include "AtomStorage.hpp"
#include "Domain.hpp"

namespace ClassicMD {

/// Classical MD simulation. A step is its integrator's step: the scheme runs the step
/// pipeline (boundaries, forces) between its halves. The integrator is assigned, not owned
/// (setIntegrator): replacing it leaves the simulation running; without one a step does
/// nothing. run() steps with a fixed period until requestStop(), or back to back while
/// steps asked by runSteps() remain; composition decides whether it runs as a service.
///
/// The thread running run() owns the state. Everything else changes it through the
/// command queue it serves: extra steps and parameters run between steps. Without run()
/// commands execute at once on their callers, one at a time.
///
/// Readers get, in memory of `host`: the particles (x, y, z, DataId) after every step, copied
/// into a free buffer of a table (none free — the step publishes nothing), the elements and
/// the boundaries when they change.
class ClassicMD final : public ParticleDynamics::ParticleSourceAPI,
                        public Boundaries::BoundarySourceAPI,
                        public Async::ProgressAPI {
public:
    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host,
              const Domain* domain = nullptr, const AtomData* elements = nullptr, const Tasks::Team* team = nullptr,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : atoms_(atoms), commands_(commands), host_(host), domain_(domain), elements_(elements), team_(team),
          period_(period),
          published_(Transfer::uniqueDataset(), host, std::max<size_t>(atoms.size(), 1024), {.buffers = 3}),
          x_(published_.add<Pos::X>()), y_(published_.add<Pos::Y>()), z_(published_.add<Pos::Z>()),
          kind_(published_.add<DataId>()), view_(published_.projection(x_, y_, z_, kind_)) {
        if (elements_) {
            elementBlock_.emplace(*elements_);
            elementSchema_ = elementBlock_->schema();
        }
        publish();
    }

    /// Use `integrator` from the next step; returns once the current step is over, so the
    /// old one may go right after.
    void setIntegrator(ParticleDynamics::IntegratorAPI* integrator) {
        commands_.call([&] { integrator_ = integrator; });
    }

    ParticleDynamics::IntegratorAPI* integrator() const noexcept { return integrator_; }

    /// One step, on the owner thread (from run() or a command).
    void step() {
        if (!integrator_) return;
        integrator_->step();
        ++steps_;
        publish();
    }

    /// Publishes what changed since the last publication; step() calls it.
    void publish() {
        publishParticles();
        if (elementBlock_) {
            std::vector<std::byte> bytes(elementBlock_->bytes());
            elementBlock_->write(bytes);
            if (bytes != publishedElements_) {
                ParticleDynamics::publish(elementSource_, host_, *elementBlock_);
                publishedElements_ = std::move(bytes);
            }
        }
        if (domain_ && domain_->version() != publishedBoundaries_) {
            const auto& program = domain_->geometry().program();
            auto write = host_.allocate({.bytes = Boundaries::Published::bytes(program),
                                         .alignment = 16,
                                         .schema = Boundaries::Published::Schema});
            Boundaries::Published::encode(Transfer::Cpu::map(write), domain_->space(), program);
            boundaries_.publish(std::move(write));
            publishedBoundaries_ = domain_->version();
        }
    }

    /// `count` steps back to back, from the owner thread; without run() — at once, here.
    void runSteps(uint64_t count) {
        if (!integrator_) throw Lattice::Exception<ClassicMD>("no integrator to run");
        runFrom_ = steps_.load();
        runTo_ = runFrom_ + count;
        if (!commands_.serving())
            while (running()) step();
    }

    Async::Progress progress() const override {
        const uint64_t from = runFrom_, to = runTo_, done = std::min<uint64_t>(steps_, to) - from;
        return {.phase = done < to - from ? "run" : "done", .done = done, .total = to - from, .unit = "steps"};
    }

    void run() {
        commands_.beginServing();
        auto next = std::chrono::steady_clock::now();
        while (!stop_) {
            if (running()) {
                commands_.runUntil(std::chrono::steady_clock::now(), [this] { return stop_.load(); });
            } else {
                commands_.runUntil(next, [this] { return stop_ || running(); });
            }
            if (stop_) break;
            step();
            next = std::chrono::steady_clock::now() + period_;
        }
        commands_.endServing();
    }

    void requestStop() {
        stop_ = true;
        commands_.wake();
    }

    Transfer::Source& particles() override { return published_.source(); }
    const Data::Table::View& particleView() const override { return view_; }
    Transfer::Source* kinds() override { return elements_ ? &elementSource_ : nullptr; }
    std::span<const Data::ColumnInfo> kindColumns() const override { return elementSchema_; }
    /// Without a domain nothing is published here.
    Transfer::Source& boundaries() override { return boundaries_; }

    [[nodiscard]] size_t steps() const noexcept { return steps_; }

    glm::vec3 cellSize{};

private:
    bool running() const noexcept { return integrator_ && steps_ < runTo_; }

    void publishParticles() {
        const size_t rows = atoms_.size();
        if (rows > published_.capacity()) published_.reserve(std::max(rows, published_.capacity() * 3 / 2));
        auto write = published_.tryWrite();
        if (!write) return;
        write->resize(rows);
        const auto copy = [&](size_t begin, size_t end) {
            const auto part = [&](auto column, const auto* from) {
                std::copy(from + begin, from + end, write->column(column).data() + begin);
            };
            part(x_, atoms_.getCol<Pos::X>());
            part(y_, atoms_.getCol<Pos::Y>());
            part(z_, atoms_.getCol<Pos::Z>());
            part(kind_, atoms_.getCol<DataId>());
        };
        if (team_)
            team_->forRows(rows, copy);
        else
            copy(0, rows);
        write->publish();
    }

    AtomStorage& atoms_;
    Tasks::Queue& commands_;
    Transfer::StorageProviderAPI& host_;
    ParticleDynamics::IntegratorAPI* integrator_ = nullptr;
    const Domain* domain_ = nullptr;
    const AtomData* elements_ = nullptr;
    const Tasks::Team* team_ = nullptr;
    std::chrono::milliseconds period_;
    std::atomic<bool> stop_{false};
    std::atomic<size_t> steps_{0};
    std::atomic<uint64_t> runFrom_{0}, runTo_{0};
    Data::Table published_;
    Data::Column<Pos::X> x_;
    Data::Column<Pos::Y> y_;
    Data::Column<Pos::Z> z_;
    Data::Column<DataId> kind_;
    Data::Table::View view_;
    std::optional<Data::ColumnsBlock> elementBlock_;
    std::vector<Data::ColumnInfo> elementSchema_;
    std::vector<std::byte> publishedElements_;
    Transfer::Source elementSource_{Transfer::uniqueDataset()};
    Transfer::Source boundaries_{Transfer::uniqueDataset()};
    uint64_t publishedBoundaries_ = 0;
};

}
