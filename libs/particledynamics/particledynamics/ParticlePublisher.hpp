#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include <parallel/Stage.hpp>
#include <tasks/Team.hpp>

#include "ParticleSource.hpp"
#include "Fields.hpp"
#include "Particles.hpp"

namespace ParticleDynamics {

/// Стадия публикации частиц: последние версии позиций и поля вида Kind всех частей — подряд,
/// новой версией таблицы при каждом запуске; таблица видов — только при её изменении. Читатели
/// видят данные этой точки конвейера. Версии полей — в памяти CPU.
template<class Kind>
class ParticlePublisher final : public ParticleSourceAPI, public Parallel::StageAPI {
public:
    ParticlePublisher(Particles& particles, Transfer::StorageProviderAPI& host, const Lattice::Table* kinds = nullptr,
                      const Tasks::Team* team = nullptr)
        : particles_(particles), host_(host), team_(team),
          table_(Transfer::uniqueDataset(), host, std::max<size_t>(rows(), 1024), {.buffers = 3}),
          x_(table_.add<Pos::X>()), y_(table_.add<Pos::Y>()), z_(table_.add<Pos::Z>()), kind_(table_.add<Kind>()),
          columns_(table_.projection(x_, y_, z_, kind_)) {
        if (kinds) {
            kinds_.emplace(*kinds);
            kindSchema_ = kinds_->schema();
        }
        run();
    }

    Parallel::StageAccess access() const override { return {.reads = Parallel::fields<Pos, Kind>()}; }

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
    size_t rows() const {
        size_t total = 0;
        for (size_t part = 0; part < particles_.parts().count(); ++part) total += particles_.rows(part);
        return total;
    }

    /// Новая версия таблицы, если у всех частей уже есть версии позиций и видов.
    void publishParticles() {
        auto& parts = particles_.parts();
        std::vector<std::pair<Transfer::ReadLease, Transfer::ReadLease>> leases;
        for (size_t part = 0; part < parts.count(); ++part) {
            const auto pos = parts.field<Pos>(part).source().latest();
            const auto kind = parts.field<Kind>(part).source().latest();
            if (!pos || !kind) return;
            leases.emplace_back(pos->read(), kind->read());
        }
        const size_t total = rows();
        if (total > table_.capacity()) table_.reserve(std::max(total, table_.capacity() * 3 / 2));
        auto write = table_.write(total);
        if (!write) return;
        size_t at = 0;
        for (size_t part = 0; part < parts.count(); ++part) {
            const size_t n = particles_.rows(part);
            const auto pos = Data::Cpu::read<Pos>(leases[part].first, n);
            const auto kind = Data::Cpu::read<Kind>(leases[part].second, n);
            const auto copy = [&](size_t begin, size_t end) {
                const auto rows = [&](auto column, auto from) {
                    std::ranges::copy(from.subspan(begin, end - begin), write->column(column).data() + at + begin);
                };
                rows(x_, pos.template column<Pos::X>());
                rows(y_, pos.template column<Pos::Y>());
                rows(z_, pos.template column<Pos::Z>());
                rows(kind_, kind.template column<Kind>());
            };
            if (team_)
                team_->forRows(n, copy);
            else
                copy(0, n);
            at += n;
        }
        write->publish();
    }

    Particles& particles_;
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
