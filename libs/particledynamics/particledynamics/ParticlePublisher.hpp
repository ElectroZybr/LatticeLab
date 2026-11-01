#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include <parallel/Stage.hpp>
#include <tasks/Team.hpp>

#include "ParticleSource.hpp"
#include "ParticleStorage.hpp"

namespace ParticleDynamics {

/// Стадия публикации частиц: позиции и колонка вида Kind — новой версией таблицы при каждом
/// запуске, таблица видов — только при её изменении. Читатели видят данные этой точки конвейера.
template<class Kind>
class ParticlePublisher final : public ParticleSourceAPI, public Parallel::StageAPI {
public:
    ParticlePublisher(ParticleStorage& particles, Transfer::StorageProviderAPI& host,
                      const Lattice::Table* kinds = nullptr, const Tasks::Team* team = nullptr)
        : particles_(particles), host_(host), team_(team),
          table_(Transfer::uniqueDataset(), host, std::max<size_t>(particles.size(), 1024), {.buffers = 3}),
          x_(table_.add<Pos::X>()), y_(table_.add<Pos::Y>()), z_(table_.add<Pos::Z>()), kind_(table_.add<Kind>()),
          columns_(table_.projection(x_, y_, z_, kind_)) {
        if (kinds) {
            kinds_.emplace(*kinds);
            kindSchema_ = kinds_->schema();
        }
        run();
    }

    Parallel::StageAccess access() const override {
        return {.reads = Parallel::columns<Pos::X, Pos::Y, Pos::Z, Kind>()};
    }

    void run() override {
        publishParticles();
        if (!kinds_) return;
        std::vector<std::byte> bytes(kinds_->bytes());
        kinds_->write(bytes);
        if (bytes == publishedKinds_) return;
        ParticleDynamics::publish(kindSource_, host_, *kinds_);
        publishedKinds_ = std::move(bytes);
    }

    Transfer::Source& particles() override { return table_.source(); }
    const Data::Table::Columns& particleColumns() const override { return columns_; }
    Transfer::Source* kinds() override { return kinds_ ? &kindSource_ : nullptr; }
    std::span<const Data::ColumnInfo> kindColumns() const override { return kindSchema_; }

private:
    void publishParticles() {
        const size_t rows = particles_.size();
        if (rows > table_.capacity()) table_.reserve(std::max(rows, table_.capacity() * 3 / 2));
        auto write = table_.tryWrite(rows);
        if (!write) return;
        const auto copy = [&](size_t begin, size_t end) {
            const auto part = [&](auto column, const auto* from) {
                std::copy(from + begin, from + end, write->column(column).data() + begin);
            };
            part(x_, particles_.getCol<Pos::X>());
            part(y_, particles_.getCol<Pos::Y>());
            part(z_, particles_.getCol<Pos::Z>());
            part(kind_, particles_.getCol<Kind>());
        };
        if (team_)
            team_->forRows(rows, copy);
        else
            copy(0, rows);
        write->publish();
    }

    ParticleStorage& particles_;
    Transfer::StorageProviderAPI& host_;
    const Tasks::Team* team_;
    Data::Table table_;
    Data::Column<Pos::X> x_;
    Data::Column<Pos::Y> y_;
    Data::Column<Pos::Z> z_;
    Data::Column<Kind> kind_;
    Data::Table::Columns columns_;
    std::optional<Data::ColumnsBlock> kinds_;
    std::vector<Data::ColumnInfo> kindSchema_;
    std::vector<std::byte> publishedKinds_;
    Transfer::Source kindSource_{Transfer::uniqueDataset()};
};

}
