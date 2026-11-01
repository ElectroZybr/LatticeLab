#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/BoundarySource.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <transfercpu/Storage.hpp>

#include "AtomData.hpp"
#include "AtomStorage.hpp"
#include "Domain.hpp"

namespace ClassicMD {

/// Шаг симуляции: интегратор и публикация после него. Шагает его цикл (Tasks::Loop).
class ClassicMD final : public ParticleDynamics::ParticleSourceAPI,
                        public Boundaries::BoundarySourceAPI,
                        public Lattice::PipelineAPI {
public:
    ClassicMD(AtomStorage& atoms, Tasks::Queue& commands, Transfer::StorageProviderAPI& host,
              const Domain* domain = nullptr, const AtomData* elements = nullptr, const Tasks::Team* team = nullptr)
        : atoms_(atoms), commands_(commands), host_(host), domain_(domain), elements_(elements), team_(team),
          published_(Transfer::uniqueDataset(), host, std::max<size_t>(atoms.size(), 1024), {.buffers = 3}),
          x_(published_.add<Pos::X>()), y_(published_.add<Pos::Y>()), z_(published_.add<Pos::Z>()),
          kind_(published_.add<DataId>()), columns_(published_.projection(x_, y_, z_, kind_)) {
        if (elements_) {
            elementBlock_.emplace(*elements_);
            elementSchema_ = elementBlock_->schema();
        }
        publish();
    }

    void setIntegrator(ParticleDynamics::IntegratorAPI* integrator) {
        commands_.call([&] { integrator_ = integrator; });
    }

    ParticleDynamics::IntegratorAPI* integrator() const noexcept { return integrator_; }

    /// Один шаг на потоке-владельце; без интегратора — ничего.
    void run() override {
        if (!integrator_) return;
        integrator_->step();
        publish();
    }

    /// Publishes what changed since the last publication; run() calls it.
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

    Transfer::Source& particles() override { return published_.source(); }
    const Data::Table::Columns& particleColumns() const override { return columns_; }
    Transfer::Source* kinds() override { return elements_ ? &elementSource_ : nullptr; }
    std::span<const Data::ColumnInfo> kindColumns() const override { return elementSchema_; }
    Transfer::Source& boundaries() override { return boundaries_; }

private:
    void publishParticles() {
        const size_t rows = atoms_.size();
        if (rows > published_.capacity()) published_.reserve(std::max(rows, published_.capacity() * 3 / 2));
        auto write = published_.tryWrite(rows);
        if (!write) return;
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
    Data::Table published_;
    Data::Column<Pos::X> x_;
    Data::Column<Pos::Y> y_;
    Data::Column<Pos::Z> z_;
    Data::Column<DataId> kind_;
    Data::Table::Columns columns_;
    std::optional<Data::ColumnsBlock> elementBlock_;
    std::vector<Data::ColumnInfo> elementSchema_;
    std::vector<std::byte> publishedElements_;
    Transfer::Source elementSource_{Transfer::uniqueDataset()};
    Transfer::Source boundaries_{Transfer::uniqueDataset()};
    uint64_t publishedBoundaries_ = 0;
};

}
