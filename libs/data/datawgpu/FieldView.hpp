#pragma once

#include <cstdint>
#include <type_traits>

#include <data/Schema.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Types.hpp>
#include <wgpu/Types.hpp>

namespace Data::Wgpu {

/// Поле одной части на GPU: буфер версии и смещения колонок в нём (поддерживаются любые типы
/// колонок). Заголовок лежит сразу после данных поля.
template<class Tag>
class FieldView {
public:
    FieldView(const ::Wgpu::Buffer& buffer, const ::Transfer::Layout& layout, size_t rows)
        : buffer_(&buffer), capacity_((layout.bytes - FieldSchema::HeaderBytes) / Field<Tag>::rowBytes()), rows_(rows) {
        if (rows > capacity_) throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, capacity_);
    }
    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return capacity_; }
    uint64_t dataBytes() const noexcept { return uint64_t(Field<Tag>::rowBytes()) * capacity_; }
    uint64_t headerOffset() const noexcept { return dataBytes(); }

    /// Начало колонки в байтах от начала буфера.
    template<class Column>
    uint64_t byteOffset() const {
        constexpr auto at = Field<Tag>::template index<Column>();
        static_assert(at < Field<Tag>::columns, "the column is not in this field");
        return uint64_t(Field<Tag>::template rowOffset<at>()) * capacity_;
    }
    /// Начало колонки в элементах её типа: `field[offset + row]` в шейдере.
    template<class Column>
    uint64_t offset() const {
        return byteOffset<Column>() / sizeof(typename Column::type);
    }

private:
    const ::Wgpu::Buffer* buffer_;
    size_t capacity_;
    size_t rows_;
};

} // namespace Data::Wgpu
