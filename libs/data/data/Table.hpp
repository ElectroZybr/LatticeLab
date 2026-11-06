#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <typeindex>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer/Versions.hpp>

#include "Field.hpp"

namespace Data {

/// Схемы, в которых поле записывало версии: читатель доставленной версии находит её схему по
/// ключу раскладки. Общая с читателями других потоков.
class Schemas {
public:
    void add(const FieldSchema& schema) {
        std::lock_guard lock(mutex_);
        if (!locked(schema.key())) known_.push_back(std::make_shared<const FieldSchema>(schema));
    }
    std::shared_ptr<const FieldSchema> find(uint64_t key) const {
        std::lock_guard lock(mutex_);
        return locked(key);
    }

private:
    std::shared_ptr<const FieldSchema> locked(uint64_t key) const {
        for (const auto& schema : known_)
            if (schema->key() == key) return schema;
        return nullptr;
    }

    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<const FieldSchema>> known_;
};

/// Таблица: строки, разрезанные на части, и поля — колонки, которые пишутся вместе. У каждого
/// поля каждой части свои версии (`Transfer::Versions`) в доменах писателей; справочник — одна
/// часть. Поле объявляет тег (`add<Pos>()`) или список колонок во время работы. Методы — в
/// контексте владельца; перед уничтожением — close() и обслуживание доменов до idle().
class Table {
    using Error = Lattice::Exception<Table>;

public:
    struct Shape {
        size_t parts = 1;
        size_t capacity = 0; // строк в части
    };
    using FieldId = uint32_t;

    explicit Table(Shape shape)
        : parts_(shape.parts), capacity_(FieldSchema::round(shape.capacity)), rows_(shape.parts) {}
    ~Table() { close(); }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    size_t count() const noexcept { return parts_; }
    /// Строк в части, кратно 16.
    size_t capacity() const noexcept { return capacity_; }
    size_t rows(size_t part) const { return rows_.at(part); }
    void setRows(size_t part, size_t rows) {
        if (rows > capacity_) throw Error("part {}: {} rows in capacity {}", part, rows, capacity_);
        rows_.at(part) = rows;
    }

    template<class Tag>
    FieldId add(Transfer::PoolLimits limits = {.buffers = 2}) {
        if (find(typeid(Tag))) throw Error("field '{}' already exists", Lattice::typeName<Tag>());
        return add(std::string(Lattice::typeName<Tag>()), typeid(Tag), Field<Tag>::schema(capacity_).columns, limits);
    }
    /// Поле из колонок, известных только во время работы.
    FieldId add(std::string name, std::vector<ColumnSchema> columns, Transfer::PoolLimits limits = {.buffers = 2}) {
        return add(std::move(name), std::nullopt, std::move(columns), limits);
    }
    void remove(FieldId field) {
        auto& entry = at(field);
        for (auto& versions : entry.parts) versions->close();
        entry.removed = true;
    }

    template<class Tag>
    FieldId id() const {
        if (const auto found = find(typeid(Tag))) return *found;
        throw Error("no field '{}'", Lattice::typeName<Tag>());
    }
    std::optional<FieldId> find(std::type_index tag) const {
        for (FieldId i = 0; i < fields_.size(); ++i)
            if (!fields_[i].removed && fields_[i].tag == tag) return i;
        return std::nullopt;
    }
    std::optional<FieldId> find(std::string_view name) const {
        for (FieldId i = 0; i < fields_.size(); ++i)
            if (!fields_[i].removed && fields_[i].name == name) return i;
        return std::nullopt;
    }
    /// Поля по порядку объявления.
    std::vector<FieldId> fields() const {
        std::vector<FieldId> result;
        for (FieldId i = 0; i < fields_.size(); ++i)
            if (!fields_[i].removed) result.push_back(i);
        return result;
    }
    const std::string& name(FieldId field) const { return at(field).name; }
    const FieldSchema& schema(FieldId field) const { return at(field).schema; }
    /// Все схемы поля — для читателей доставленных версий.
    std::shared_ptr<const Schemas> schemas(FieldId field) const { return at(field).schemas; }

    template<class Tag>
    Transfer::Versions& field(size_t part) {
        return field(id<Tag>(), part);
    }
    /// Поле по типу тега: для исполнителя программы, которому тег известен только как тип.
    Transfer::Versions& field(std::type_index tag, size_t part) {
        if (const auto found = find(tag)) return field(*found, part);
        throw Error("no field '{}'", tag.name());
    }
    Transfer::Versions& field(FieldId field, size_t part) { return *at(field).parts.at(part); }

    /// Новая ёмкость: последние версии всех полей переписываются в новую раскладку в памяти
    /// `memory`, где они должны лежать.
    void reserve(size_t capacity, Transfer::DomainAPI& memory) {
        capacity = FieldSchema::round(capacity);
        if (capacity <= capacity_) return;
        for (auto& entry : fields_) {
            if (entry.removed) continue;
            FieldSchema next{entry.schema.columns, capacity};
            for (size_t part = 0; part < parts_; ++part) {
                auto& versions = *entry.parts[part];
                const auto latest = versions.source().latest();
                versions.relayout(next.layout());
                if (!latest) continue;
                const auto old = latest->read();
                auto write = versions.write(memory);
                if (!write) throw Error("no free buffer to grow field '{}'", entry.name);
                const auto from = Cpu::columns(old, entry.schema);
                const auto to = Cpu::columns(*write, next);
                for (size_t c = 0; c < next.columns.size(); ++c)
                    std::memcpy(to.element(c, 0), from.element(c, 0), from.rows() * next.columns[c].type.size);
                to.setRows(from.rows());
                versions.publish(std::move(*write));
            }
            entry.schema = std::move(next);
            entry.schemas->add(entry.schema);
        }
        capacity_ = capacity;
    }

    void close() {
        for (auto& entry : fields_)
            for (auto& versions : entry.parts) versions->close();
    }
    bool idle() const {
        for (const auto& entry : fields_)
            for (const auto& versions : entry.parts)
                if (!versions->idle()) return false;
        return true;
    }

private:
    struct Entry {
        std::string name;
        std::optional<std::type_index> tag;
        FieldSchema schema;
        std::shared_ptr<Schemas> schemas;
        std::vector<std::unique_ptr<Transfer::Versions>> parts;
        bool removed = false;
    };
    FieldId add(std::string name, std::optional<std::type_index> tag, std::vector<ColumnSchema> columns,
                Transfer::PoolLimits limits) {
        if (find(name)) throw Error("field '{}' already exists", name);
        if (columns.empty()) throw Error("field '{}' has no columns", name);
        auto& entry = fields_.emplace_back(Entry{.name = std::move(name),
                                                 .tag = tag,
                                                 .schema = {std::move(columns), capacity_},
                                                 .schemas = std::make_shared<Schemas>()});
        entry.schemas->add(entry.schema);
        for (size_t part = 0; part < parts_; ++part)
            entry.parts.push_back(
                std::make_unique<Transfer::Versions>(Transfer::uniqueDataset(), entry.schema.layout(), limits));
        return FieldId(fields_.size() - 1);
    }
    const Entry& at(FieldId field) const {
        if (field >= fields_.size() || fields_[field].removed) throw Error("no field {}", field);
        return fields_[field];
    }
    Entry& at(FieldId field) { return const_cast<Entry&>(std::as_const(*this).at(field)); }

    size_t parts_;
    size_t capacity_;
    std::vector<size_t> rows_;
    std::vector<Entry> fields_;
};

namespace Cpu {
/// Последняя версия поля части в памяти CPU; пусто, если версии ещё нет.
inline std::optional<Transfer::ReadLease> latest(Transfer::Versions& versions) {
    const auto version = versions.source().latest();
    if (!version) return std::nullopt;
    return version->read();
}
}

}
