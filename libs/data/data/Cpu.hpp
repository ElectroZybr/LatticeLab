#pragma once

#include <cstring>
#include <optional>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfercpu/Storage.hpp>

#include "ArrayView.hpp"
#include "FieldView.hpp"
#include "Table.hpp"
#include "TensorView.hpp"

namespace Data::Cpu {

template<class T>
ArrayView<const T> read(const Transfer::ReadLease& lease) {
    return ArrayView<const T>::fromBytes(Transfer::Cpu::map(lease), lease.storage().layout().schema);
}

template<class T>
ArrayView<T> write(Transfer::WriteLease& lease) {
    return ArrayView<T>::fromBytes(Transfer::Cpu::map(lease), lease.storage().layout().schema);
}

template<class T, size_t Rank>
TensorView<const T, Rank> read(const Transfer::ReadLease& lease, const typename TensorView<T, Rank>::Shape& shape) {
    return {read<T>(lease).values(), shape};
}

template<class T, size_t Rank>
TensorView<T, Rank> write(Transfer::WriteLease& lease, const typename TensorView<T, Rank>::Shape& shape) {
    return {write<T>(lease).values(), shape};
}

template<class Tag>
FieldView<Tag, const std::byte> read(const Transfer::ReadLease& lease, size_t rows) {
    const auto bytes = Transfer::Cpu::map(lease);
    const FieldView<Tag, const std::byte> view{bytes, rows};
    if (lease.storage().layout().schema != Field<Tag>::schema(view.capacity()).key())
        throw Lattice::Exception<FieldView<Tag, const std::byte>>("field schema does not match '{}'",
                                                                  Lattice::typeName<Tag>());
    return view;
}

/// Новая версия поля из `rows` строк; заголовок для читателей пишется сразу.
template<class Tag>
FieldView<Tag, std::byte> write(Transfer::WriteLease& lease, size_t rows) {
    const auto bytes = Transfer::Cpu::map(lease);
    const FieldView<Tag, std::byte> view{bytes, rows};
    const auto schema = Field<Tag>::schema(view.capacity());
    if (lease.storage().layout().schema != schema.key())
        throw Lattice::Exception<FieldView<Tag, std::byte>>("field schema does not match '{}'",
                                                            Lattice::typeName<Tag>());
    ColumnsView<std::byte>{bytes, schema}.setRows(rows);
    return view;
}

inline ColumnsView<const std::byte> columns(const Transfer::ReadLease& lease, const FieldSchema& schema) {
    return {Transfer::Cpu::map(lease), schema};
}

inline ColumnsView<std::byte> columns(Transfer::WriteLease& lease, const FieldSchema& schema) {
    return {Transfer::Cpu::map(lease), schema};
}

/// Последняя версия в памяти CPU; пусто, если версии ещё нет.
inline std::optional<Transfer::ReadLease> latest(const Transfer::Versions& versions) {
    const auto version = versions.source().latest();
    if (!version) return std::nullopt;
    return version->read();
}

/// Увеличивает ёмкость таблицы и переписывает последние версии всех полей на CPU.
inline void grow(Table& table, size_t capacity, Transfer::DomainAPI& memory) {
    capacity = FieldSchema::round(capacity);
    if (capacity <= table.capacity()) return;

    struct Saved {
        Table::FieldId field;
        FieldSchema schema;
        std::vector<std::optional<Transfer::Snapshot>> parts;
    };
    const auto fieldIds = table.fields();
    std::vector<Saved> saved;
    saved.reserve(fieldIds.size());
    for (const auto fid : fieldIds) {
        Saved entry{.field = fid, .schema = table.schema(fid), .parts = {}};
        entry.parts.reserve(table.count());
        for (size_t part = 0; part < table.count(); ++part)
            entry.parts.push_back(table.field(fid, part).source().latest());
        saved.push_back(std::move(entry));
    }

    table.relayout(capacity);

    for (const auto& entry : saved) {
        const auto& next = table.schema(entry.field);
        for (size_t part = 0; part < table.count(); ++part) {
            if (!entry.parts[part]) continue;
            auto& versions = table.field(entry.field, part);
            const auto old = entry.parts[part]->read();
            auto lease = versions.write(memory);
            if (!lease) throw Lattice::Exception<Table>("no free buffer to grow field '{}'", table.name(entry.field));
            const auto from = columns(old, entry.schema);
            const auto to = columns(*lease, next);
            for (size_t c = 0; c < next.columns.size(); ++c)
                std::memcpy(to.element(c, 0), from.element(c, 0), from.rows() * next.columns[c].type.size);
            to.setRows(from.rows());
            versions.publish(std::move(*lease));
        }
    }
}

} // namespace Data::Cpu
