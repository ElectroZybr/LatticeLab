#pragma once

#include <cstdint>
#include <type_traits>

#include <data/Schema.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Types.hpp>
#include <wgpu/Resources.hpp>

namespace Data::Wgpu {

/// Поле одной части на GPU: буфер версии и смещения колонок в нём (поддерживаются любые типы
/// колонок). Заголовок лежит сразу после данных поля.
template<class Tag>
class FieldView {
public:
    FieldView(const ::Wgpu::Buffer& buffer, const ::Transfer::Layout& layout, size_t rows)
        : buffer_(&buffer), capacity_(0), rows_(rows) {
        if (layout.bytes < FieldSchema::HeaderBytes)
            throw Lattice::Exception<FieldView>("{} bytes too small for a field header", layout.bytes);
        if (layout.bytes > buffer.size()) throw Lattice::Exception<FieldView>("field exceeds its GPU allocation");
        const uint64_t data = layout.bytes - FieldSchema::HeaderBytes;
        constexpr uint64_t rowSize = Data::Field<Tag>::rowBytes();
        if (data % rowSize != 0)
            throw Lattice::Exception<FieldView>("{} data bytes not divisible by row size {}", data, rowSize);
        capacity_ = size_t(data / rowSize);
        if (capacity_ == 0 || capacity_ % 64 != 0)
            throw Lattice::Exception<FieldView>("field capacity {} must be a nonzero multiple of 64", capacity_);
        if (layout.schema != Data::Field<Tag>::schema(capacity_).key())
            throw Lattice::Exception<FieldView>("field schema does not match '{}'", Lattice::typeName<Tag>());
        if (rows > capacity_) throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, capacity_);
    }
    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return capacity_; }
    uint64_t dataBytes() const noexcept { return uint64_t(Data::Field<Tag>::rowBytes()) * capacity_; }
    uint64_t headerOffset() const noexcept { return dataBytes(); }

    /// Начало колонки в байтах от начала буфера.
    template<class Column>
    uint64_t byteOffset() const {
        constexpr auto at = Data::Field<Tag>::template index<Column>();
        static_assert(at < Data::Field<Tag>::columns, "the column is not in this field");
        return uint64_t(Data::Field<Tag>::template rowOffset<at>()) * capacity_;
    }
    /// Начало колонки в элементах её типа: `field[offset + row]` в шейдере.
    template<class Column>
    uint64_t offset() const {
        const uint64_t bytes = byteOffset<Column>();
        constexpr uint64_t elemSize = sizeof(typename Column::type);
        if (bytes % elemSize != 0)
            throw Lattice::Exception<FieldView>("column offset {} is not aligned to {} bytes", bytes, elemSize);
        return bytes / elemSize;
    }

private:
    const ::Wgpu::Buffer* buffer_;
    size_t capacity_;
    size_t rows_;
};

template<class Tag>
using Field = FieldView<Tag>;

} // namespace Data::Wgpu
