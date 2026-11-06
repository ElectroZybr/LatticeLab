#pragma once

#include <memory>
#include <optional>

#include <transfer/Input.hpp>

#include "Publication.hpp"
#include "Table.hpp"

namespace Data {

/// Последняя версия поля одной части в памяти читателя (рендер на GPU): колонки — по схеме этой
/// версии, строки — в её заголовке. Номера колонок не меняются между версиями, меняется только
/// их место (ёмкость). Перед уничтожением — close() и обслуживание домена до idle().
class FieldInput {
public:
    /// Доставленная версия в любом домене; живёт, пока жива Version.
    class Version {
    public:
        const std::shared_ptr<const Transfer::ReadLease>& lease() const noexcept { return lease_; }
        const FieldSchema& schema() const noexcept { return *schema_; }
        /// Начало колонки в байтах — для шейдера.
        uint64_t offset(size_t column) const { return schema_->offset(column); }
        /// Начало заголовка в байтах: первое слово — строки версии.
        uint64_t header() const { return schema_->header(); }
        size_t capacity() const noexcept { return schema_->capacity; }

    private:
        Version(std::shared_ptr<const Transfer::ReadLease> lease, std::shared_ptr<const FieldSchema> schema)
            : lease_(std::move(lease)), schema_(std::move(schema)) {}
        std::shared_ptr<const Transfer::ReadLease> lease_;
        std::shared_ptr<const FieldSchema> schema_;
        friend class FieldInput;
    };

    FieldInput(Table& table, Table::FieldId field, size_t part, Transfer::DomainAPI& domain,
               Transfer::LinkOptions options = {})
        : schema_(table.schema(field)), schemas_(table.schemas(field)),
          input_(table.field(field, part).source(), domain, std::move(options)) {}

    /// Опубликованные версии поля части: только точки publish(), а не рабочие версии шага.
    FieldInput(Publication& publication, Table::FieldId field, size_t part, Transfer::DomainAPI& domain,
               Transfer::LinkOptions options = {})
        : schema_(publication.table().schema(field)), schemas_(publication.table().schemas(field)),
          input_(publication.source(field, part), domain, std::move(options)) {}

    /// Схема на момент создания: колонки по имени, пока версий нет.
    const FieldSchema& schema() const noexcept { return schema_; }

    /// Пусто до первой доставки и после close().
    std::optional<Version> latest() const {
        auto lease = input_.latest();
        if (!lease) return std::nullopt;
        auto schema = schemas_->find(lease->storage().layout().schema);
        if (!schema) throw Lattice::Exception<FieldInput>("a version of an unknown layout");
        return Version{std::move(lease), std::move(schema)};
    }

    Transfer::TransferStats stats() const { return input_.stats(); }
    std::exception_ptr error() const { return input_.error(); }
    void close() { input_.close(); }
    bool idle() const { return input_.idle(); }

private:
    FieldSchema schema_;
    std::shared_ptr<const Schemas> schemas_;
    Transfer::Input input_;
};

}
