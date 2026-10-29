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
#include <tasks/Queue.hpp>
#include <transfercpu/Storage.hpp>
#include <glm/vec3.hpp>

#include "AtomData.hpp"
#include "AtomStorage.hpp"
#include "Domain.hpp"

namespace ClassicMD {

/// Classical MD simulation. A step is its integrator's step: the scheme runs the step
/// pipeline (boundaries, forces) between its halves. The integrator is assigned, not owned
/// (setIntegrator): replacing it leaves the simulation running; without one a step does
/// nothing. run() steps with a fixed period until requestStop(); composition decides
/// whether it runs as a service.
///
/// The thread running run() owns the state. Everything else changes it through the
/// command queue it serves: extra steps and parameters run between steps. Without run()
/// commands execute at once on their callers, one at a time.
///
/// Readers get the state as published data in host memory of `host`: after every step the
/// particles (x, y, z, DataId) as a version of a table of two buffers — a step finding both
/// held by readers publishes nothing and does not wait —, the elements they index (AtomData's 32-bit columns: mass,
/// color, radius, …) when they changed, and the boundaries when the box or the shape
/// changed. It does not know who reads them.
class ClassicMD final : public ParticleDynamics::ParticleSourceAPI, public Boundaries::BoundarySourceAPI {
public:
    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host,
              const Domain* domain = nullptr, const AtomData* elements = nullptr,
              std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : atoms_(atoms), commands_(commands), host_(host), domain_(domain), elements_(elements), period_(period),
          published_(Transfer::uniqueDataset(), host, std::max<size_t>(atoms.size(), 1024)),
          x_(published_.add<Pos::X>()), y_(published_.add<Pos::Y>()), z_(published_.add<Pos::Z>()),
          kind_(published_.add<DataId>()), view_(published_.projection(x_, y_, z_, kind_)),
          particleSchema_{{std::string(Pos::X::name), Data::ColumnType::F32},
                          {std::string(Pos::Y::name), Data::ColumnType::F32},
                          {std::string(Pos::Z::name), Data::ColumnType::F32},
                          {std::string(DataId::name), Data::ColumnType::U32}} {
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

    void run() {
        commands_.beginServing();
        auto next = std::chrono::steady_clock::now();
        while (!stop_) {
            commands_.runUntil(next, [this] { return stop_.load(); });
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
    std::span<const Data::ColumnInfo> particleColumns() const override { return particleSchema_; }
    const Data::Table::View& particleView() const override { return view_; }
    Transfer::Source* kinds() override { return elements_ ? &elementSource_ : nullptr; }
    std::span<const Data::ColumnInfo> kindColumns() const override { return elementSchema_; }
    /// Without a domain nothing is published here.
    Transfer::Source& boundaries() override { return boundaries_; }

    [[nodiscard]] size_t steps() const noexcept { return steps_; }

    glm::vec3 cellSize{};

private:
    /// Columns of the atoms into a free buffer of the published table; none free — skipped.
    void publishParticles() {
        const size_t rows = atoms_.size();
        if (rows > published_.capacity()) published_.reserve(std::max(rows, published_.capacity() * 3 / 2));
        auto write = published_.tryWrite();
        if (!write) return;
        write->resize(rows);
        std::memcpy(write->column(x_).data(), atoms_.getCol<Pos::X>(), rows * sizeof(float));
        std::memcpy(write->column(y_).data(), atoms_.getCol<Pos::Y>(), rows * sizeof(float));
        std::memcpy(write->column(z_).data(), atoms_.getCol<Pos::Z>(), rows * sizeof(float));
        std::memcpy(write->column(kind_).data(), atoms_.getCol<DataId>(), rows * sizeof(uint32_t));
        write->publish();
    }

    AtomStorage& atoms_;
    Tasks::Queue& commands_;
    Transfer::StorageProviderAPI& host_;
    ParticleDynamics::IntegratorAPI* integrator_ = nullptr;
    const Domain* domain_ = nullptr;
    const AtomData* elements_ = nullptr;
    std::chrono::milliseconds period_;
    std::atomic<bool> stop_{false};
    std::atomic<size_t> steps_{0};
    Data::Table published_;
    Data::Column<Pos::X> x_;
    Data::Column<Pos::Y> y_;
    Data::Column<Pos::Z> z_;
    Data::Column<DataId> kind_;
    Data::Table::View view_;
    std::vector<Data::ColumnInfo> particleSchema_;
    std::optional<Data::ColumnsBlock> elementBlock_;
    std::vector<Data::ColumnInfo> elementSchema_;
    std::vector<std::byte> publishedElements_;
    Transfer::Source elementSource_{Transfer::uniqueDataset()};
    Transfer::Source boundaries_{Transfer::uniqueDataset()};
    uint64_t publishedBoundaries_ = 0;
};

}
