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

#include <Lattice/kernel/TableAPI.hpp>
#include <Lattice/tools/Exception.hpp>
#include <transfer/BufferPool.hpp>
#include <transfer/Projection.hpp>
#include <transfer/Source.hpp>
#include <transfercpu/Storage.hpp>

#include "SoA.hpp"

namespace Data {

/// A column of one table: its index there and, through the tag, its type. Obtained once
/// (Table::add, Table::find), then every access is an index — no lookup by name.
template<class Tag>
struct Column {
    uint8_t index;
};

/// The columns of a table in index order and its capacity in rows. A removed column keeps
/// its index, inactive: the indices of the others do not move.
struct TableSchema {
    struct Entry {
        std::string name;
        Lattice::TableType type;
        bool active = true;
    };
    std::vector<Entry> columns;
    size_t capacity = 0;

    /// Where everything lies in a buffer: a 64-byte header, then each active column on a
    /// cache line, capacity rows long.
    struct Header {
        uint32_t rows, capacity, columns, pad;
        uint64_t schema;
        uint8_t reserved[40];
    };
    static_assert(sizeof(Header) == 64);

    std::vector<uint64_t> offsets() const {
        std::vector<uint64_t> result(columns.size(), 0);
        uint64_t at = sizeof(Header);
        for (size_t i = 0; i < columns.size(); ++i) {
            if (!columns[i].active) continue;
            at = (at + 63) / 64 * 64;
            result[i] = at;
            at += columns[i].type.size * capacity;
        }
        return result;
    }
    uint64_t bytes() const {
        uint64_t end = sizeof(Header);
        const auto at = offsets();
        for (size_t i = 0; i < columns.size(); ++i)
            if (columns[i].active) end = at[i] + columns[i].type.size * capacity;
        return (end + 63) / 64 * 64;
    }
    /// The same names, types, order and capacity give the same key.
    uint64_t key() const {
        uint64_t hash = 0xcbf29ce484222325;
        const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3; };
        for (const auto& column : columns) {
            for (char c : column.name) mix(uint8_t(c));
            for (char c : column.type.name) mix(uint8_t(c));
            mix(column.active);
        }
        mix(capacity);
        return hash;
    }
    Transfer::Layout layout() const { return {.bytes = bytes(), .alignment = 64, .schema = key()}; }
};

/// A table resource: columns added at run time, typed by their tags, in buffers of a
/// Transfer pool (two by default: a version readers hold while the next is written). A new
/// column or capacity is a new layout — the next version starts a new epoch; versions
/// readers hold keep theirs. Owner and writer belong to one execution context.
class Table {
    using Error = Lattice::Exception<Table>;

public:
    /// Access to the columns of one buffer: offsets of its layout, rows from its header.
    template<class Byte>
    class Access {
    public:
        size_t rows() const noexcept { return header().rows; }
        template<class Tag>
        auto column(Column<Tag> column) const {
            using T = std::conditional_t<std::is_const_v<Byte>, const typename Tag::type, typename Tag::type>;
            const auto at = offset(column.index);
            return std::span<T>{reinterpret_cast<T*>(bytes_.data() + at), rows()};
        }

    protected:
        Access(std::span<Byte> bytes, std::vector<std::pair<uint8_t, uint64_t>> offsets)
            : bytes_(bytes), offsets_(std::move(offsets)) {}
        const TableSchema::Header& header() const {
            return *reinterpret_cast<const TableSchema::Header*>(bytes_.data());
        }
        uint64_t offset(uint8_t index) const {
            for (const auto& [column, at] : offsets_)
                if (column == index) return at;
            throw Error("column {} is not in this buffer", index);
        }
        std::span<Byte> bytes_;
        std::vector<std::pair<uint8_t, uint64_t>> offsets_;
    };

    /// A version for reading: its lease keeps the buffer while the Read lives.
    class Read : public Access<const std::byte> {
    public:
        Transfer::Stamp stamp() const { return lease_.stamp(); }
        Transfer::Snapshot snapshot() const { return lease_.snapshot(); }
        void releaseAfter(const Transfer::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        Read(Transfer::ReadLease lease, std::vector<std::pair<uint8_t, uint64_t>> offsets)
            : Access(Transfer::Cpu::map(lease), std::move(offsets)), lease_(std::move(lease)) {}
        Transfer::ReadLease lease_;
        friend class Table;
        friend class View;
    };

    /// The next version: a free buffer of the pool, its old contents unspecified. Rows up to
    /// the capacity; publish() makes it the latest version.
    class Write : public Access<std::byte> {
    public:
        void resize(size_t rows) {
            if (rows > capacity_) throw Error("{} rows in a table of capacity {}", rows, capacity_);
            header().rows = uint32_t(rows);
        }
        Transfer::Snapshot publish(Transfer::Changes changes = Transfer::Changes::full(),
                                   Transfer::Completion produced = {}) {
            auto snapshot = write_.publish(std::move(changes), std::move(produced));
            table_->rows_ = rows();
            return snapshot;
        }

    private:
        Write(Table& table, Transfer::WriteLease lease, std::vector<std::pair<uint8_t, uint64_t>> offsets)
            : Access(Transfer::Cpu::map(lease), std::move(offsets)), table_(&table), capacity_(table.capacity()),
              write_(table, std::move(lease)) {
            auto& head = header();
            head = {};
            head.rows = uint32_t(table.rows_);
            head.capacity = uint32_t(capacity_);
            head.columns = uint32_t(table.schema_.columns.size());
            head.schema = table.schema_.key();
        }
        TableSchema::Header& header() { return *reinterpret_cast<TableSchema::Header*>(bytes_.data()); }
        struct Pending {
            Pending(Table& table, Transfer::WriteLease lease) : table(&table), lease(std::move(lease)) {}
            Transfer::Snapshot publish(Transfer::Changes changes, Transfer::Completion produced) {
                return table->source_.publish(std::move(lease), std::move(changes), std::move(produced));
            }
            Table* table;
            Transfer::WriteLease lease;
        };
        Table* table_;
        size_t capacity_;
        Pending write_;
        friend class Table;
    };

    /// Every schema the table has had, by key: a reader of an older version finds its columns.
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

    /// Some columns of a table for a reader: the rule of the Transfer projection that moves
    /// only them (and the header with the rows) for each layout of the table, and reading of a
    /// delivered version of it. Shared by the Link that moves it and the code that reads it.
    class View {
    public:
        Transfer::Projector transfer() const {
            return Transfer::Projector::Rule{
                [state = state_](const Transfer::Layout& source) { return state->project(source); }};
        }
        Read read(Transfer::ReadLease lease) const {
            auto offsets = state_->packed(lease.storage().layout().schema);
            return Read{std::move(lease), std::move(offsets)};
        }
        /// The table's columns in the view, in table order.
        std::span<const uint8_t> columns() const noexcept { return state_->columns; }
        std::span<const TableSchema::Entry> entries() const noexcept { return state_->entries; }
        /// Byte offset of the `position`-th column of the view in a delivered version of `layout`
        /// (for readers that address the buffer themselves, a GPU shader).
        uint64_t offset(size_t position, const Transfer::Layout& layout) const {
            return state_->packed(layout.schema).at(position).second;
        }
        /// Rows a version of `layout` has room for (its rows are in its header).
        size_t capacity(const Transfer::Layout& layout) const { return state_->capacity(layout.schema); }

    private:
        struct State {
            std::shared_ptr<Schemas> schemas;
            std::vector<uint8_t> columns; // in source order
            std::vector<TableSchema::Entry> entries;
            std::mutex mutex;
            std::vector<std::pair<uint64_t, std::vector<std::pair<uint8_t, uint64_t>>>> placed;
            std::vector<std::pair<uint64_t, size_t>> capacities; // of projected layouts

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
            /// The view's columns in a version of a layout: projected, or a whole version.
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
        explicit View(std::shared_ptr<State> state) : state_(std::move(state)) {}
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
    /// The column of a tag, if the table has it.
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

    std::optional<Write> tryWrite() {
        if (!pool_) {
            pool_ = std::make_unique<Transfer::BufferPool>(provider_, layout(), limits_);
            std::lock_guard lock(schemas_->mutex);
            schemas_->known.push_back(schema_);
        }
        auto lease = pool_->tryAcquire();
        if (!lease) return std::nullopt;
        return Write{*this, std::move(*lease), all()};
    }
    /// The latest version, unless none is published or its producer is pending; in its own layout.
    std::optional<Read> tryRead() const {
        auto snapshot = source_.latest();
        if (!snapshot || snapshot->produced().status() == Transfer::Completion::Status::Pending) return std::nullopt;
        return read(snapshot->read());
    }
    /// Reading of a version of any layout of this table, delivered elsewhere too.
    Read read(Transfer::ReadLease lease) const {
        const auto key = lease.storage().layout().schema;
        return Read{std::move(lease), key == schema_.key() ? all() : all(schemas_->find(key))};
    }

    /// The columns `columns…` and the header for a reader, in any layout the table gets later.
    template<class... Tags>
    View projection(Column<Tags>... columns) const {
        auto state = std::make_shared<typename View::State>();
        state->schemas = schemas_;
        state->columns = {columns.index...};
        std::ranges::sort(state->columns);
        for (const auto index : state->columns) state->entries.push_back(schema_.columns.at(index));
        return View{std::move(state)};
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
