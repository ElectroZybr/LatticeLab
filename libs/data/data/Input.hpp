#pragma once

#include <memory>
#include <optional>
#include <utility>

#include <lattice-tools/Exception.hpp>
#include <transfer/Input.hpp>

#include "Array.hpp"
#include "Publication.hpp"
#include "Table.hpp"

namespace Data {

/// Последняя версия чужого массива в домене читателя; схема проверяется один раз при `read()`.
/// Перед уничтожением — close() и обслуживание домена до idle().
template<class T>
class ArrayInput {
public:
    ArrayInput(Transfer::SourceAPI& source, Transfer::DomainAPI& domain, Transfer::LinkOptions options = {})
        : input_(source, domain, std::move(options)) {}
    ArrayInput(Array<T>& source, Transfer::DomainAPI& domain, Transfer::LinkOptions options = {})
        : ArrayInput(source.source(), domain, std::move(options)) {}

    std::optional<Transfer::ReadLease> read() const {
        auto lease = input_.read();
        if (!lease) return std::nullopt;
        const auto& layout = lease->storage().layout();
        (void)ArrayView<T>::count(layout.bytes, layout.schema);
        return lease;
    }

    Transfer::TransferStats stats() const { return input_.stats(); }
    std::exception_ptr error() const { return input_.error(); }
    void close() { input_.close(); }
    bool idle() const { return input_.idle(); }

private:
    Transfer::Input input_;
};

/// Последняя версия поля одной части в домене читателя: колонки — по схеме этой версии,
/// строки — в её заголовке. Перед уничтожением — close() и обслуживание домена до idle().
class FieldInput {
public:
    class Version {
    public:
        const Transfer::ReadLease& lease() const noexcept { return lease_; }
        Transfer::ReadLease& lease() noexcept { return lease_; }
        const FieldSchema& schema() const noexcept { return *schema_; }
        uint64_t offset(size_t column) const { return schema_->offset(column); }
        uint64_t header() const { return schema_->header(); }
        size_t capacity() const noexcept { return schema_->capacity; }
        Transfer::Stamp stamp() const { return lease_.stamp(); }
        Transfer::DomainId domain() const { return lease_.storage().domain(); }
        void releaseAfter(const Async::Completion& consumed) { lease_.releaseAfter(consumed); }

    private:
        Version(Transfer::ReadLease lease, std::shared_ptr<const FieldSchema> schema)
            : lease_(std::move(lease)), schema_(std::move(schema)) {}
        Transfer::ReadLease lease_;
        std::shared_ptr<const FieldSchema> schema_;
        friend class FieldInput;
    };

    FieldInput(Table& table, Table::FieldId field, size_t part, Transfer::DomainAPI& domain,
               Transfer::LinkOptions options = {})
        : schema_(table.schema(field)), schemas_(table.schemas(field)),
          input_(table.field(field, part).source(), domain, std::move(options)) {}

    FieldInput(Publication& publication, Table::FieldId field, size_t part, Transfer::DomainAPI& domain,
               Transfer::LinkOptions options = {})
        : schema_(publication.table().schema(field)), schemas_(publication.table().schemas(field)),
          input_(publication.source(field, part), domain, std::move(options)) {}

    /// Схема на момент создания: колонки по имени, пока версий нет.
    const FieldSchema& schema() const noexcept { return schema_; }

    /// Последняя доставленная версия; пусто до первой доставки и после close().
    std::optional<Version> read() const {
        auto lease = input_.read();
        if (!lease) return std::nullopt;
        auto schema = schemas_->find(lease->storage().layout().schema);
        if (!schema) throw Lattice::Exception<FieldInput>("a version of an unknown layout");
        return Version{std::move(*lease), std::move(schema)};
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

} // namespace Data
