#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <typeindex>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer/Versions.hpp>

#include "Buffer.hpp"
#include "Schema.hpp"

namespace Data {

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
        : id_(Detail::nextResourceId()), alive_(std::make_shared<std::atomic<bool>>(true)), parts_(shape.parts),
          capacity_(FieldSchema::round(shape.capacity)), meta_(shape.parts) {}
    ~Table() {
        alive_->store(false, std::memory_order_release);
        close();
    }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    uint64_t id() const noexcept { return id_; }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return alive_; }
    size_t count() const noexcept { return parts_; }
    /// Строк в части, кратно 64.
    size_t capacity() const noexcept { return capacity_; }
    size_t rows(size_t part) const { return meta_.at(part).owned; }
    void setRows(size_t part, size_t rows) {
        if (rows > capacity_) throw Error("part {}: {} rows in capacity {}", part, rows, capacity_);
        setMeta(part, {uint32_t(rows), uint32_t(rows)});
    }
    PartMeta meta(size_t part) const { return meta_.at(part); }
    void setMeta(size_t part, PartMeta meta) {
        if (meta.total > capacity_) throw Error("part {}: {} total rows in capacity {}", part, meta.total, capacity_);
        if (meta.owned > meta.total)
            throw Error("part {}: {} owned rows exceed {} total rows", part, meta.owned, meta.total);
        meta_.at(part) = meta;
        for (auto& entry : fields_)
            if (!entry.removed) entry.meta[part] = meta;
    }
    PartMeta fieldMeta(FieldId field, size_t part) const { return at(field).meta.at(part); }
    template<class Tag>
    PartMeta fieldMeta(size_t part) const {
        return fieldMeta(id<Tag>(), part);
    }
    void setFieldMeta(FieldId field, size_t part, PartMeta meta) {
        if (meta.total > capacity_) throw Error("part {}: {} total rows in capacity {}", part, meta.total, capacity_);
        if (meta.owned > meta.total)
            throw Error("part {}: {} owned rows exceed {} total rows", part, meta.owned, meta.total);
        at(field).meta.at(part) = meta;
    }
    template<class Tag>
    void setFieldMeta(size_t part, PartMeta meta) {
        setFieldMeta(id<Tag>(), part, meta);
    }

    template<class Tag>
    FieldId add(Transfer::PoolLimits limits = {.buffers = 2}, ResourceRole role = ResourceRole::State) {
        if (findByTypeKey(Lattice::typeKey<Tag>())) throw Error("field '{}' already exists", Lattice::typeName<Tag>());
        return add(std::string(Lattice::typeName<Tag>()), typeid(Tag), Lattice::typeKey<Tag>(),
                   Field<Tag>::schema(capacity_).columns, limits, role);
    }
    /// Поле из колонок, известных только во время работы.
    FieldId add(std::string name, std::vector<ColumnSchema> columns, Transfer::PoolLimits limits = {.buffers = 2},
                ResourceRole role = ResourceRole::State) {
        return add(std::move(name), std::nullopt, {}, std::move(columns), limits, role);
    }
    void remove(FieldId field) {
        auto& entry = at(field);
        for (auto& versions : entry.parts) versions->close();
        entry.removed = true;
    }

    template<class Tag>
    FieldId id() const {
        if (const auto found = findByTypeKey(Lattice::typeKey<Tag>())) return *found;
        throw Error("no field '{}'", Lattice::typeName<Tag>());
    }
    std::optional<FieldId> find(std::type_index tag) const {
        for (FieldId i = 0; i < fields_.size(); ++i)
            if (!fields_[i].removed && fields_[i].tag == tag) return i;
        return std::nullopt;
    }
    std::optional<FieldId> findByTypeKey(std::string_view key) const {
        if (key.empty()) return std::nullopt;
        for (FieldId i = 0; i < fields_.size(); ++i)
            if (!fields_[i].removed && fields_[i].typeKey == key) return i;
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
    ResourceRole role(FieldId field) const { return at(field).role; }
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

    /// Новая ёмкость следующих версий: раскладка и реестр схем обновляются без копирования.
    /// Перенос существующих строк выполняет доменный помощник (например, `Data::Cpu::grow`).
    void relayout(size_t capacity) {
        capacity = FieldSchema::round(capacity);
        if (capacity <= capacity_) return;
        for (auto& entry : fields_) {
            if (entry.removed) continue;
            entry.schema = FieldSchema{entry.schema.columns, capacity};
            entry.schemas->add(entry.schema);
            const auto layout = entry.schema.layout();
            for (auto& versions : entry.parts) versions->relayout(layout);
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
        std::string_view typeKey;
        FieldSchema schema;
        std::shared_ptr<Schemas> schemas;
        std::vector<std::unique_ptr<Transfer::Versions>> parts;
        std::vector<PartMeta> meta;
        ResourceRole role = ResourceRole::State;
        bool removed = false;
    };
    FieldId add(std::string name, std::optional<std::type_index> tag, std::string_view typeKey,
                std::vector<ColumnSchema> columns, Transfer::PoolLimits limits, ResourceRole role) {
        if (find(name)) throw Error("field '{}' already exists", name);
        if (columns.empty()) throw Error("field '{}' has no columns", name);
        auto& entry = fields_.emplace_back(Entry{.name = std::move(name),
                                                 .tag = tag,
                                                 .typeKey = typeKey,
                                                 .schema = {std::move(columns), capacity_},
                                                 .schemas = std::make_shared<Schemas>(),
                                                 .meta = meta_,
                                                 .role = role});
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

    uint64_t id_;
    std::shared_ptr<std::atomic<bool>> alive_;
    size_t parts_;
    size_t capacity_;
    std::vector<PartMeta> meta_;
    std::vector<Entry> fields_;
};

} // namespace Data
