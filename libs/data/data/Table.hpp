#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <lattice-tools/TableAPI.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/BufferPool.hpp>
#include <transfer/Projection.hpp>
#include <transfer/Source.hpp>
#include <transfercpu/Storage.hpp>

#include "SoA.hpp"
#include "TableView.hpp"

namespace Data {

/// Владеющая таблица: колонки добавляются во время работы, версии в пуле Transfer.
/// Новая колонка или ёмкость — новая раскладка; версии у читателей остаются в своей.
class Table {
    using Error = Lattice::Exception<Table>;

public:
    /// Версия для чтения; живёт, пока жив Read.
    class Read : public TableView<const std::byte> {
    public:
        Transfer::Stamp stamp() const { return lease_.stamp(); }
        Transfer::Snapshot snapshot() const { return lease_.snapshot(); }
        void releaseAfter(const Async::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        Read(Transfer::ReadLease lease, std::vector<std::pair<uint8_t, uint64_t>> offsets)
            : TableView(Transfer::Cpu::map(lease), std::move(offsets)), lease_(std::move(lease)) {}
        Transfer::ReadLease lease_;
        friend class Table;
        friend class Columns;
    };

    /// Следующая версия: старое содержимое не определено, publish() делает её последней.
    class Write : public TableView<std::byte> {
    public:
        Transfer::Snapshot publish(Transfer::Changes changes = Transfer::Changes::full(),
                                   Async::Completion produced = {}) {
            auto snapshot = write_.publish(std::move(changes), std::move(produced));
            table_->rows_ = rows();
            return snapshot;
        }

    private:
        Write(Table& table, Transfer::WriteLease lease, std::vector<std::pair<uint8_t, uint64_t>> offsets, size_t rows)
            : TableView(Transfer::Cpu::map(lease), std::move(offsets)), table_(&table),
              write_(table, std::move(lease)) {
            auto& head = header();
            head = {};
            head.rows = uint32_t(rows);
            head.capacity = uint32_t(table.capacity());
            head.columns = uint32_t(table.schema_.columns.size());
            head.schema = table.schema_.key();
        }
        TableSchema::Header& header() { return *reinterpret_cast<TableSchema::Header*>(bytes_.data()); }
        struct Pending {
            Pending(Table& table, Transfer::WriteLease lease) : table(&table), lease(std::move(lease)) {}
            Transfer::Snapshot publish(Transfer::Changes changes, Async::Completion produced) {
                return table->source_.publish(std::move(lease), std::move(changes), std::move(produced));
            }
            Table* table;
            Transfer::WriteLease lease;
        };
        Table* table_;
        Pending write_;
        friend class Table;
    };

    /// Все схемы таблицы по ключу: читатель старой версии находит её колонки.
    struct Schemas {
        std::mutex mutex;
        std::vector<TableSchema> known;
        TableSchema find(uint64_t key) {
            std::lock_guard lock(mutex);
            for (const auto& schema : known)
                if (schema.key() == key) return schema;
            throw Error("no schema of this table has the key {}", key);
        }
    };

    /// Выбор колонок для читателя: Transfer везёт только их и заголовок, в любой раскладке таблицы.
    class Columns {
    public:
        Transfer::Projector transfer() const {
            return Transfer::Projector::Rule{
                [state = state_](const Transfer::Layout& source) { return state->project(source); }};
        }
        Read read(Transfer::ReadLease lease) const {
            auto offsets = state_->packed(lease.storage().layout().schema);
            return Read{std::move(lease), std::move(offsets)};
        }
        /// Номера выбранных колонок в порядке таблицы.
        std::span<const uint8_t> indices() const noexcept { return state_->columns; }
        std::span<const TableSchema::Entry> entries() const noexcept { return state_->entries; }
        /// Смещение `position`-й выбранной колонки в доставленной версии раскладки `layout`.
        uint64_t offset(size_t position, const Transfer::Layout& layout) const {
            return state_->packed(layout.schema).at(position).second;
        }
        /// Ёмкость раскладки `layout` в строках.
        size_t capacity(const Transfer::Layout& layout) const { return state_->capacity(layout.schema); }

    private:
        struct State {
            std::shared_ptr<Schemas> schemas;
            std::vector<uint8_t> columns; // в порядке таблицы
            std::vector<TableSchema::Entry> entries;
            std::mutex mutex;
            std::vector<std::pair<uint64_t, std::vector<std::pair<uint8_t, uint64_t>>>> placed;
            std::vector<std::pair<uint64_t, size_t>> capacities; // по раскладкам проекции

            Transfer::Projection project(const Transfer::Layout& source) {
                const auto schema = schemas->find(source.schema);
                const auto at = schema.offsets();
                std::vector<Transfer::ByteRange> parts{{0, sizeof(TableSchema::Header)}};
                std::vector<std::pair<uint8_t, uint64_t>> offsets;
                uint64_t packed = sizeof(TableSchema::Header);
                for (const auto index : columns) {
                    if (index >= schema.columns.size() || !schema.columns[index].active)
                        throw Error("no column {} in this layout of the table", index);
                    const uint64_t bytes = schema.columns[index].type.size * schema.capacity;
                    parts.push_back({at[index], bytes});
                    offsets.emplace_back(index, packed);
                    packed += bytes;
                }
                Transfer::Projection projection{std::move(parts)};
                const auto key = projection.layout(source).schema;
                std::lock_guard lock(mutex);
                if (std::ranges::find(placed, key, &decltype(placed)::value_type::first) == placed.end()) {
                    placed.emplace_back(key, std::move(offsets));
                    capacities.emplace_back(key, schema.capacity);
                }
                return projection;
            }
            size_t capacity(uint64_t key) {
                {
                    std::lock_guard lock(mutex);
                    for (const auto& [layout, rows] : capacities)
                        if (layout == key) return rows;
                }
                return schemas->find(key).capacity;
            }
            /// Смещения выбранных колонок: в проекции или в целой версии.
            std::vector<std::pair<uint8_t, uint64_t>> packed(uint64_t key) {
                {
                    std::lock_guard lock(mutex);
                    for (const auto& [layout, offsets] : placed)
                        if (layout == key) return offsets;
                }
                const auto schema = schemas->find(key);
                const auto at = schema.offsets();
                std::vector<std::pair<uint8_t, uint64_t>> offsets;
                for (const auto index : columns) offsets.emplace_back(index, at.at(index));
                return offsets;
            }
        };
        explicit Columns(std::shared_ptr<State> state) : state_(std::move(state)) {}
        std::shared_ptr<State> state_;
        friend class Table;
    };

    Table(Transfer::DatasetId dataset, Transfer::StorageProviderAPI& provider, size_t capacity,
          Transfer::PoolLimits limits = {.buffers = 2})
        : provider_(provider), limits_(limits), source_(dataset) {
        schema_.capacity = capacity;
    }
    ~Table() { source_.close(); }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    template<class Tag>
    Column<Tag> add() {
        const auto name = columnName<Tag>();
        for (const auto& column : schema_.columns)
            if (column.active && column.name == name) throw Error("column '{}' already exists", name);
        if (schema_.columns.size() == 255) throw Error("a table has at most 255 columns");
        schema_.columns.push_back({std::string(name), Lattice::tableType<typename Tag::type>()});
        pool_.reset();
        return {uint8_t(schema_.columns.size() - 1)};
    }
    template<class Tag>
    void remove(Column<Tag> column) {
        entry(column).active = false;
        pool_.reset();
    }
    /// Колонка тега, если она есть.
    template<class Tag>
    std::optional<Column<Tag>> find() const {
        const auto name = columnName<Tag>();
        for (size_t i = 0; i < schema_.columns.size(); ++i) {
            const auto& column = schema_.columns[i];
            if (column.active && column.name == name && column.type.template is<typename Tag::type>())
                return Column<Tag>{uint8_t(i)};
        }
        return std::nullopt;
    }
    void reserve(size_t capacity) {
        if (capacity < rows_) throw Error("capacity {} below {} rows", capacity, rows_);
        schema_.capacity = capacity;
        pool_.reset();
    }

    size_t capacity() const noexcept { return schema_.capacity; }
    size_t rows() const noexcept { return rows_; }
    const TableSchema& schema() const noexcept { return schema_; }
    Transfer::Layout layout() const { return schema_.layout(); }
    Transfer::Source& source() noexcept { return source_; }
    Transfer::PoolStats poolStats() const { return pool_ ? pool_->stats() : Transfer::PoolStats{}; }

    /// Следующая версия из `rows` строк; пусто, пока читатели держат все буферы.
    std::optional<Write> tryWrite(size_t rows) {
        if (rows > capacity()) throw Error("{} rows in a table of capacity {}", rows, capacity());
        if (!pool_) {
            pool_ = std::make_unique<Transfer::BufferPool>(provider_, layout(), limits_);
            std::lock_guard lock(schemas_->mutex);
            schemas_->known.push_back(schema_);
        }
        auto lease = pool_->tryAcquire();
        if (!lease) return std::nullopt;
        return Write{*this, std::move(*lease), all(), rows};
    }
    /// Последняя версия; пусто, если её нет или она ещё не готова.
    std::optional<Read> tryRead() const {
        auto snapshot = source_.latest();
        if (!snapshot || snapshot->produced().status() == Async::Completion::Status::Pending) return std::nullopt;
        return read(snapshot->read());
    }
    /// Чтение версии любой раскладки этой таблицы, в том числе доставленной.
    Read read(Transfer::ReadLease lease) const {
        const auto key = lease.storage().layout().schema;
        return Read{std::move(lease), key == schema_.key() ? all() : all(schemas_->find(key))};
    }

    /// Выбор колонок `columns…` для читателя.
    template<class... Tags>
    Columns projection(Column<Tags>... columns) const {
        auto state = std::make_shared<typename Columns::State>();
        state->schemas = schemas_;
        state->columns = {columns.index...};
        std::ranges::sort(state->columns);
        for (const auto index : state->columns) state->entries.push_back(schema_.columns.at(index));
        return Columns{std::move(state)};
    }

private:
    template<class Tag>
    TableSchema::Entry& entry(Column<Tag> column) {
        if (column.index >= schema_.columns.size() || !schema_.columns[column.index].active)
            throw Error("no column {}", column.index);
        return schema_.columns[column.index];
    }
    std::vector<std::pair<uint8_t, uint64_t>> all() const { return all(schema_); }
    static std::vector<std::pair<uint8_t, uint64_t>> all(const TableSchema& schema) {
        std::vector<std::pair<uint8_t, uint64_t>> result;
        const auto at = schema.offsets();
        for (size_t i = 0; i < schema.columns.size(); ++i)
            if (schema.columns[i].active) result.emplace_back(uint8_t(i), at[i]);
        return result;
    }
    Transfer::StorageProviderAPI& provider_;
    Transfer::PoolLimits limits_;
    TableSchema schema_;
    size_t rows_ = 0;
    std::unique_ptr<Transfer::BufferPool> pool_;
    std::shared_ptr<Schemas> schemas_ = std::make_shared<Schemas>();
    Transfer::Source source_;
};

}
